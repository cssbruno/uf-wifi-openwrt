"""Opt-in native pon0 test. No host module loading, disks or guest NICs."""
import argparse
from contextlib import contextmanager
import gzip
import hashlib
import io
import json
import lzma
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from typing import NamedTuple
from zipfile import ZipFile, ZipInfo
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import EXAMPLES, GPON as HERE, INCLUDES, TESTS, router_controller

import descriptor_history
import endpoint_history
import gem_history
import gmac_history
import omci_history
import scheduler_history
import signal_history
import queue_profile
from test_europa import link, inode
from mips_tools import extract_tools
import offline
from queue_routes import ASSIGNMENT, IDLE, LIMITS, PHASES, REQUEST, SESSION
import traffic_report


def run(*args, **opts):
    return subprocess.run(args, check=True, **opts)


def guest_link_modules(root, kernel):
    """Resolve the guest's VLAN and bridge modules, loading shared dependencies once."""
    deps = []
    for module in ('8021q', 'bridge', 'dummy'):
        deps.extend(run('modprobe', '--show-depends', '--ignore-install', '-S', kernel, module,
                        stdout=subprocess.PIPE, text=True).stdout.splitlines())
    paths = []
    for line in dict.fromkeys(deps):
        action, name, *_ = line.split()
        if action == 'builtin':
            continue
        path = Path(name)
        if action != 'insmod' or not path.resolve().is_relative_to(Path('/lib/modules', kernel).resolve()):
            raise ValueError('Unexpected guest network dependency')
        data = path.read_bytes()
        if path.suffix == '.xz':
            data = lzma.decompress(data)
        elif path.suffix == '.gz':
            data = gzip.decompress(data)
        elif path.suffix == '.zst':
            data = run('zstd', '-dc', path, stdout=subprocess.PIPE).stdout
        if not data.startswith(b'\x7fELF'):
            raise ValueError('Invalid guest network module')
        dest = root/f'link-{len(paths)}.ko'
        dest.write_bytes(data)
        paths.append('/'+dest.name)
    (root/'modules').write_text(''.join(p+'\n' for p in [*paths, '/onu_lab.ko']))


def check_bindings(output):
    captures = [line.removeprefix(b'Guest binding ') for line in output.splitlines()
                if line.startswith(b'Guest binding ')]
    if len(captures) != 8 or captures[0] != (EXAMPLES/'onu.status').read_bytes().rstrip():
        raise RuntimeError('Missing or unexpected live service capture')
    olt = (EXAMPLES/'olt.json').read_bytes()
    snapshots = [offline.parse_binding(raw) for raw in captures]
    ((first, service), (second, restored), (before, old), (after, new), (final, renewed),
     (boot, grant), (isolated, clean), (fresh, recovered)) = snapshots
    if (offline.compare_capture(olt, captures[0])[1] or restored != service or
            second != dict(first, revision=6, generation=10) or
            before['epoch'] <= second['epoch'] or after['epoch'] != before['epoch'] + 1 or
            before['generation'] <= second['generation'] or after['generation'] != before['generation'] + 1 or
            before['revision'] != 4 or after['revision'] != 4 or
            old != dict(service, vlans=[600], untagged=False) or old != new or
            # Additional grants exercise GEM and scheduler readback, plus lease mismatches.
            final != dict(after, generation=after['generation'] + 12 + 63 + 121 + 3 + 39 + 4) or renewed != new or
            boot != dict(final, epoch=final['epoch'] + 1, generation=final['generation'] + 1) or grant != renewed or
            isolated != dict(boot, epoch=boot['epoch'] + 1, generation=boot['generation'] + 1) or clean != grant or
            fresh != dict(isolated, epoch=isolated['epoch'] + 1, generation=isolated['generation'] + 1) or
            recovered != clean):
        raise RuntimeError('Inconsistent provisioned service or stale session readback')
    print('Compared eight service captures through reprovisioning, failed offers and four outages.')


def queue_capture(output, crc):
    """Keep only the virtual scheduler request and its six observed states."""
    rows = [line.split()[2:] for line in output.splitlines() if line.startswith(b'Guest queue ')]
    if len(rows) != 7 or rows[0][:1] != [b'offer']:
        raise RuntimeError('Missing guest queue trace')
    template = json.loads((EXAMPLES/'queues.json').read_bytes(), object_pairs_hook=offline.unique)
    record = {k: template[k] for k in ('sid_omcc', 'slot_omcc', 'routes')}
    offer = dict(zip((*SESSION, *ASSIGNMENT, *REQUEST), map(int, rows[0][1:]), strict=True))
    samples = []
    for i, row in enumerate(rows[1:]):
        if not row or row[0] != str(i).encode():
            raise RuntimeError('Out-of-order guest queue trace')
        states = ('rx_active', 'tx_active', *IDLE)
        sample = dict(zip(('ns', *SESSION, *states, *LIMITS), map(int, row[1:]), strict=True))
        for key in states:
            if sample[key] not in (0, 1):
                raise RuntimeError('Invalid queue gate state')
            sample[key] = bool(sample[key])
        samples.append(dict(phase=PHASES[i], **sample))
    record = dict(format='v3', source='simulation', crc32=crc, **record, offer=offer, readings=samples)
    first = next(line.removeprefix(b'Guest binding ') for line in output.splitlines()
                 if line.startswith(b'Guest binding '))
    # The virtual board has the same routes with every image.
    profile = dict(queue_profile.load(queue_profile.GUEST), crc32=crc)
    result = queue_profile.check(profile, record, crc, offline.parse_binding(first))
    if result['active_route'] != 2:
        raise RuntimeError('Guest scheduler request and device observations disagree')
    print('Verified six actual virtual queue observations from reservation through shutdown.')
    return (json.dumps(record, ensure_ascii=False, indent=2) + '\n').encode()


class Lease(NamedTuple):
    initial: str
    active: str
    last: str
    lost: bool


def check_dhcp(output):
    """Match each unnumbered WAN and DHCP result to its preceding OMCI grant."""
    rows = [line for line in output.splitlines()
            if line.startswith((b'Guest binding ', b'wan=', b'Guest WAN ', b'Guest DHCP '))]
    if len(rows) != 40:
        raise RuntimeError('Incomplete DHCP history')
    index = None
    leases = {}
    for i, lost in enumerate((0, 0, 1, 0, 1, 1, 1, 0)):
        grant, initial, active, last, result = rows[5*i:5*i+5]
        if not (grant.startswith(b'Guest binding ') and active.startswith(b'Guest WAN ') and
                last.startswith(b'Guest WAN ')):
            raise RuntimeError('Missing grant or WAN capture for DHCP')
        try:
            info, service = offline.parse_binding(grant.removeprefix(b'Guest binding '))
            wan = offline.parse_wan(initial)
            ready = offline.parse_wan(active.removeprefix(b'Guest WAN '))
            end = offline.parse_wan(last.removeprefix(b'Guest WAN '))
        except ValueError as exc:
            raise RuntimeError('Malformed DHCP history') from exc
        generation = info['generation']
        if index is None:
            index = wan['ifindex']
        if (offline.wan_issues(ready, info, service) or ready['ifindex'] != index or ready['ipv4'] != 1 or
                ready['stale'] != 0 or
                wan != dict(ready, up=0, carrier=0, ipv4=0) or
                end != (dict(ready, generation=0, allowed=0, up=0, carrier=0, stale=1) if lost else ready)):
            raise RuntimeError('Stale or inconsistent WAN during DHCP')
        if result != (f'Guest DHCP 600 round={i+1} generation={generation} lease=120 '
                      f'dns=ok cleanup=ok retired={lost}').encode():
            raise RuntimeError('Unexpected DHCP generation, lease or withdrawal')
        key = grant.removeprefix(b'Guest binding ').decode('ascii')
        if key in leases:
            raise RuntimeError('Reused grant in DHCP history')
        leases[key] = Lease(initial.decode('ascii'), active.removeprefix(b'Guest WAN ').decode('ascii'),
                            last.removeprefix(b'Guest WAN ').decode('ascii'), bool(lost))
    print('Verified eight MIPS DHCP leases on VLAN 600, routed DNS and four lost services.')
    return leases


def lease_client_events(output):
    """Keep only the client's 32-second lease, separate from the other eight acquisitions."""
    events = []
    for row in output.splitlines():
        if row.startswith(b'Lease bound '):
            events.append('bound')
        elif not events:
            continue
        elif row.startswith(b'Lease deconfigured '):
            events.append('deconfigured')
            break
        elif row.startswith(b'Lease renewed '):
            events.append('renewed')
        elif row == b'udhcpc: sending renew to server 198.51.100.2':
            events.append('unicast')
        elif row == b'udhcpc: broadcasting renew':
            events.append('broadcast')
        elif row == b'udhcpc: lease of 198.51.100.121 obtained from 198.51.100.2, lease time 32':
            events.append('obtained')
        elif row == b'udhcpc: lease lost, entering init state':
            events.append('lost')
        elif row == b'udhcpc: broadcasting discover' and events[-1] == 'lost':
            continue
        elif row.startswith(b'udhcpc: '):
            events.append('unexpected')
    return events


def check_lease_timer(output, *, require_client=False):
    """Verify that only the DHCP lease changed during the first PON grant."""
    rows = [line for line in output.splitlines()
            if line.startswith((b'Guest WAN ', b'Guest DHCP ', b'Lease '))]
    if (len(rows) < 11 or not rows[1].startswith(b'Guest WAN ') or
            not rows[2].startswith(b'Guest DHCP 600 round=1 ') or not rows[10].startswith(b'Guest WAN ') or
            sum(row.startswith(b'Lease ') for row in rows) != 7):
        raise RuntimeError('Incomplete or misplaced DHCP timer history')
    try:
        active = offline.parse_wan(rows[1].removeprefix(b'Guest WAN '))
        if not (active['generation'] and active['allowed'] and active['carrier'] and active['ipv4'] == 1):
            raise RuntimeError('Inactive initial WAN for DHCP timer test')
        phases = ((3, b'bound', 1), (4, b'renewed', 1), (5, b'deconfigured', 0),
                  (6, b'expired', 0), (8, b'recovered', 1), (9, b'released', 0))
        for i, name, count in phases:
            prefix = b'Lease ' + name + b' '
            if (not rows[i].startswith(prefix) or
                    offline.parse_wan(rows[i][len(prefix):]) != dict(active, ipv4=count)):
                raise RuntimeError('DHCP timer phase changed the link or left the wrong address count')
    except ValueError as exc:
        raise RuntimeError('Malformed DHCP timer capture') from exc
    match = re.fullmatch(rb'Lease timing renew_ms=([1-9][0-9]{0,4}) retry_ms=([1-9][0-9]{0,4}) '
                         rb'rebind_ms=([1-9][0-9]{0,4}) deconfig_ms=([1-9][0-9]{0,4}) '
                         rb'checked_ms=([1-9][0-9]{0,4}) unicast=([1-9][0-9]?) broadcast=([1-9][0-9]?)',
                         rows[7])
    if not match:
        raise RuntimeError('Missing automatic renewal or rebinding')
    renew, retry, rebind, deconfig, checked, unicast, broadcast = map(int, match.groups())
    # Both first requests should be close to half of the 32 s lease. Bound
    # callback and VM scheduling delays separately from the expiry check.
    if not (15000 <= renew <= 25000 and 15000 <= retry <= 25000 and
            retry < rebind < deconfig <= 34000 and max(32000, deconfig) <= checked <= 36000
            and unicast + broadcast <= 20):
        raise RuntimeError('Unexpected DHCP timer or retry count')
    if require_client:
        expected = (['bound', 'unicast', 'obtained', 'renewed'] + ['unicast'] * unicast +
                    ['broadcast'] * broadcast + ['lost', 'deconfigured'])
        if lease_client_events(output) != expected:
            raise RuntimeError('DHCP client renewal sequence disagrees with server observations')
    print(f'Verified timed renewal after {renew} ms, deconfig at {deconfig} ms, empty WAN at {checked} ms, '
          f'{unicast} unicast and {broadcast} broadcast retries, recovery and release.')


def check_cutover(output):
    """Old addresses cannot cross the first live OMCI service replacement."""
    rows = [line for line in output.splitlines() if line.startswith(b'Cutover ')]
    initial = next((line for line in output.splitlines() if line.startswith(b'wan=')), b'')
    try:
        wan = offline.parse_wan(initial)
        history = [offline.parse_wan(line.removeprefix(b'Cutover ')) for line in rows]
    except ValueError as exc:
        raise RuntimeError('Malformed IPv4 cutover capture') from exc
    if not wan['ifindex'] or not wan['allowed'] or not wan['generation']:
        raise RuntimeError('No initial WAN grant')
    expected = [(0, 1, 2, 0), (1, 0, 2, 1), (1, 0, 1, 1),
                (1, 0, 0, 0), (1, 1, 1, 0), (1, 0, 0, 0)]
    if history != [dict(wan, generation=wan['generation'] + advance, up=up, carrier=up,
                        ipv4=count, stale=stale) for advance, up, count, stale in expected]:
        raise RuntimeError('Stale IPv4 block cleared early or persisted past cleanup')
    print('Verified IPv4 block across OMCI replacement, partial cleanup and new static address.')


def check_paths(output):
    paths = [dev for _, dev, _ in traffic_report.PATHS]
    lines = [line for line in output.splitlines() if line.startswith(b'Guest path ')]
    if len(lines) != len(paths):
        raise RuntimeError('Incomplete virtual path measurements')
    samples = []
    for dev, line in zip(paths, lines):
        try:
            p50, p95, up, down = traffic_report.timings(line.decode('ascii'), dev)
        except ValueError as exc:
            raise RuntimeError('Unexpected virtual path or UDP loss') from exc
        if not (0 < p50 <= p95 and up > 0 and down > 0):
            raise RuntimeError('Inconsistent virtual path timing')
        samples.append((p50, p95, up, down))
    # Aggregate over the measured transfers only. Scheduling inside TCG
    # dominates short transfers, so never gate a run on throughput or RTT.
    p50, p95, up, down = zip(*samples)
    bits = len(samples) * 32768 * 8
    print(f'Guest only: {len(samples) * 32} UDP echoes, no loss. '
          f'Per-run RTT p50 {min(p50)/1e6:.3f}–{max(p50)/1e6:.3f} ms, '
          f'p95 {min(p95)/1e6:.3f}–{max(p95)/1e6:.3f} ms. '
          f'TCP payload {bits * 1000/sum(up):.2f} up, {bits * 1000/sum(down):.2f} down (Mbit/s).')


FRAMING = b'Guest OMCI framing accepted 48 and 52 bytes, rejected three frames before admission.'
STALE_WRITES = b'Guest counted seven stale OMCI writes after dequeue.'


def check_dma(output, *, current=False):
    records = [line for line in output.splitlines() if line.startswith(b'Guest dma=')]
    # Older captures only counted the full ring and one completion beyond
    # a gap. The current fixture also checks seven rejected software copies.
    counted = output.splitlines().count(STALE_WRITES)
    if counted > 1:
        raise RuntimeError('Repeated OMCI stale write result')
    stale = 16 if current or counted else 9
    # Two held/queued deadlines expire. Two silent IRQs each produce one cached reply.
    # Late completions after LOS, supply loss and watchdog expiry must not count.
    # Four more requests arrive through NAPI. RX drift blocks all four replies.
    # The final independent O5 runs 42 new transactions and 42 retries.
    expected = [(0, 0, 0, 0, 0, 0), (40, 26, 2, stale, 0, 2),
                (44, 30, 2, stale, 2, 2), (56, 39, 2, stale, 2, 2), (140, 123, 2, stale, 2, 2)]
    if gmac_history.has_stream(output):
        # Current guest_framing rejects the bad MIC before RX accounting.
        # Older captures counted it as received but never replied to it.
        framing = output.splitlines().count(FRAMING)
        if framing > 1:
            raise RuntimeError('Repeated OMCI framing result')
        rx, tx, *rest = expected[-1]
        expected[-1] = rx + (2 if current or framing else 3), tx + 2, *rest
    # A slow host lets the periodic look find a frame just before its own IRQ.
    # That also counts as recovered. Every other number stays exact.
    found = [re.fullmatch(rb'Guest dma=v1 rx=(\d+) tx=(\d+) stalled=(\d+) stale=(\d+) recovered=(\d+) expired=(\d+)', line)
             for line in records]
    found = [tuple(map(int, match.groups())) if match else None for match in found]
    early = [0] + [have[4] - want[4] if have else -1 for have, want in zip(found, expected)]
    if len(found) != len(expected) or None in found or early != sorted(early) or early[-1] > 3 or \
            [have[:4] + have[5:] for have in found] != [want[:4] + want[5:] for want in expected]:
        raise RuntimeError(f'Unexpected OMCC DMA history: {records}')
    print('Verified DMA backpressure, nine stale descriptors, two lost IRQs and two RX deadlines.')
    if stale == 16:
        print('Verified seven stale OMCI writes discarded after dequeue.')


def check_data(output):
    records = [line for line in output.splitlines() if line.startswith(b'Guest data=')]
    if (len(records) != 5 or records[-1] != b'Guest data=unavailable' or
            records[0] != b'Guest data=v1 posted=0 completed=0 discarded=0 pending=0 busy=0 faults=0'):
        raise RuntimeError('Unexpected GMAC attachment history')
    rows = []
    for record in records[1:-1]:
        fields = (b'posted', b'completed', b'discarded', b'pending', b'busy', b'faults')
        sample = re.fullmatch(b'Guest data=v1' + b''.join(
            b' ' + field + b'=(0|[1-9][0-9]{0,9})' for field in fields), record)
        if not sample:
            raise RuntimeError('Malformed GMAC data counters')
        row = tuple(map(int, sample.groups()))
        if max(row) >= 2**32 or row[0] != sum(row[1:4]) or row[3]:
            raise RuntimeError('Unaccounted PON descriptors')
        rows.append(row)
    before, after, final = rows
    if (not before[1] or before[2:] != (1, 0, 0, 0) or
            tuple(y-x for x, y in zip(before, after)) != (13, 8, 5, 0, 1, 4) or
            final[1] <= after[1] or final[2:] != (9, 0, 1, 4)):
        raise RuntimeError('Unexpected data DMA history')
    print('Verified PON TX descriptors, nine discards, one full queue and four DMA faults including two deadlines.')


def check_ingress(output):
    records = [line for line in output.splitlines() if line.startswith(b'Guest ingress=')]
    if len(records) != 5 or records[-1] != b'Guest ingress=unavailable':
        raise RuntimeError('Unexpected PON ingress lifetime')
    try:
        start, before, after, final = [
            offline._counters('ingress', row[6:].decode('ascii')) for row in records[:-1]]
    except ValueError as exc:
        raise RuntimeError('Malformed PON ingress history') from exc
    # Four foreign SIDs and seven descriptor-path rejections in each
    # VLAN test. Lower injections never reach the GMAC admission counters.
    if (any(start.values()) or before['accepted'] == 0 or
            before != dict(accepted=before['accepted'], stale=1, inactive=1, rejected=18) or
            after != dict(before, accepted=before['accepted'] + 2, stale=61) or
            final['accepted'] <= after['accepted'] or
            final != dict(after, accepted=final['accepted'], stale=64, inactive=4)):
        raise RuntimeError('PON ingress crossed a generation or missed a rejection')
    print('Verified 64 stale RX frames, four inactive probes and 18 admission rejections.')


def check_rx_failover(output):
    """Compare the post-cutover RX count with the service and the independent LAN probe."""
    lines = output.splitlines()
    pos = [i for i, line in enumerate(lines) if line.startswith(b'rxfailover=')]
    if len(pos) != 4:
        raise RuntimeError('Incomplete recovery RX observations')
    for n, (i, cause) in enumerate(zip(pos, ('signal', 'supply', 'isolation', 'watchdog')), 1):
        if (i < 2 or not lines[i-1].startswith(f'Recovery {cause} after onu binding=v1 '.encode()) or
                lines[i] != f'rxfailover=v1 old={n} copper={2*n}'.encode()):
            raise RuntimeError('Missing or misplaced copper or stale-frame observation')
        samples = []
        for phase in ('before', 'during', 'after'):
            prefix = f'Recovery {cause} {phase} ingress '.encode()
            records = [row[len(prefix):] for row in lines[:i] if row.startswith(prefix)]
            if len(records) != 1:
                raise RuntimeError('Missing or repeated recovery RX counters')
            samples.append(offline._counters('ingress', records[0].decode('ascii')))
        before, outage, resumed = samples
        if before['stale'] != outage['stale'] or outage['inactive'] != before['inactive'] + 1:
            raise RuntimeError(f'Unexpected RX counters during {cause} withdrawal, {before} -> {outage}')
        expected = dict(outage, stale=outage['stale'] + 1)
        if resumed != expected:
            changes = ', '.join(f'{key} expected {value}, got {resumed[key]}'
                                for key, value in expected.items() if resumed[key] != value)
            raise RuntimeError(f'Unexpected RX counters after {cause} recovery ({changes})')
    print('Verified four late RX discards and eight copper frames across the same ring.')


def check_recovery(output, leases):
    # The expected service comes from the synthetic scheduler contract.
    # The virtual ONU must independently match the expected clear service.
    crc = offline.report()['crc32']
    trials = []
    olt = dict(json.loads((EXAMPLES/'olt.json').read_bytes()), vlans=[600], untagged=False)
    records = [line.decode('ascii') for line in output.splitlines() if line.startswith(b'Recovery ')]
    if len(records) != 72:
        raise RuntimeError('Incomplete recovery samples')
    lines = iter(records)
    grants = list(leases)
    outages = [(a, b) for a, b in zip(grants, grants[1:]) if leases[a].lost]
    causes = ('signal', 'supply', 'isolation', 'watchdog')
    if len(outages) != len(causes):
        raise RuntimeError('Incomplete WAN recovery history')
    for cause, (before, after) in zip(causes, outages):
        trial = dict(recovery='v4', crc32=crc, reason=cause)
        for phase in offline.PHASES:
            trial[phase] = {} if phase == 'during' else {'olt': olt}
            for field in ('guard', 'gtc', 'dma', 'data', 'ingress', 'onu'):
                line = next(lines)
                prefix = f'Recovery {cause} {phase} {field} '
                if not line.startswith(prefix):
                    raise RuntimeError('Unordered recovery samples')
                trial[phase][field] = line.removeprefix(prefix)
        if trial['before']['onu'] != before or trial['after']['onu'] != after:
            raise RuntimeError(f'{cause} recovery does not match DHCP grants')
        trial['before']['wan'] = leases[before].active
        trial['during']['wan'] = leases[before].last
        trial['after']['wan'] = leases[after].initial
        trial['after']['wan_active'] = leases[after].active
        summary, errors = offline.compare_recovery(json.dumps(trial), crc)
        if summary.get('ipv4_during_failure') != 1:
            raise RuntimeError(f'Missing residual address during {cause}')
        # The driver's own drain also returns the data frame of the last two.
        held = 0 if gmac_history.has_stream(output) and cause in ('isolation', 'watchdog') else 1
        if summary.get('pending_at_failure') != held:
            raise RuntimeError(f'Unexpected pending data descriptors during {cause}')
        if summary.get('discards_without_service') != 1:
            raise RuntimeError(f'Missing inactive RX probe during {cause}')
        if errors:
            raise RuntimeError(f'Unexpected {cause} recovery findings: {errors}')
        trials.append(trial)
    print('Compared four O5 and WAN recoveries with matching synthetic GEM observations.')
    return trials


def save_recoveries(path, trials):
    """Export only validated, synthetic recovery records, never the console log."""
    with ZipFile(path, 'x') as archive:
        for trial in trials:
            name = f"qemu-{trial['crc32']}-{trial['reason']}.json"
            archive.writestr(ZipInfo(name), json.dumps(trial, indent=2) + '\n')


def checked_traffic(output, trials):
    """Keep the two exports paired even when writing neither to disk."""
    crc = trials[0]['crc32']
    stream = io.BytesIO()
    save_recoveries(stream, trials)
    series = stream.getvalue()
    doc = traffic_report.export(output, crc, series)
    raw = (json.dumps(doc, indent=2) + '\n').encode('ascii')
    summary, errors = offline.compare_traffic(raw, crc, series)
    if errors or not summary['series_checked'] or len(raw) > 65536:
        raise RuntimeError(f'Inconsistent traffic and recovery records: {errors}')
    print(f"Verified {len(summary['rounds'])} duplex runs, {summary['dns_queries']} routed DNS "
          f"queries and {len(summary['failures'])} timed outages against the recovery records.")
    endpoints = endpoint_history.export(output, crc, raw, summary, series=series)
    print('Verified 12 LAN exchanges, 96 UDP datagrams in each direction across the four outages.')
    print("Verified IPv4 routing for 14 DNS exchanges, four withdrawals and ten rejected management routes.")
    print("Verified both Linux endpoints against DMA before and after each virtual IP run.")
    return raw, endpoints


def check_gtc(output):
    records = [line for line in output.splitlines() if line.startswith(b'Guest gtc=')]
    # 25 paired failures, mid-ACK expiry, 15 gate, 11 live and four Set faults.
    expected = [(0, 0, 0), (82, 9, 7), (83, 9, 7), (87, 9, 7), (88, 9, 7)]
    if len(records) != len(expected):
        raise RuntimeError('Incomplete GTC history')
    previous = 0
    for i, (line, (o5, expired, faults)) in enumerate(zip(records, expected)):
        sample = re.fullmatch(rb'Guest gtc=v1 o5=%d to1=%d polled=(0|[1-9][0-9]{0,9}) irq_faults=%d'
                              % (o5, expired, faults), line)
        # RTNL may let the watchdog see a pending event ahead of its
        # thread. At least the three deliberately withheld IRQs must count.
        if not sample or not previous + (3 if i == 2 else 0) <= int(sample[1]) <= 0xffffffff:
            raise RuntimeError('Incorrect activation, deadline or IRQ counters')
        previous = int(sample[1])
        if not i and previous:
            raise RuntimeError('Nonzero GTC counters before attach')
    print('Verified GTC deadlines, IRQs and 88 O5 entries including 81 OMCC fault trials.')


def check_guard(output):
    records = [line for line in output.splitlines() if line.startswith(b'Guest guard=')]
    expected = [('idle', 'supply', 2, 0), ('running', 'supply', 2, 0),
                ('idle', 'signal', 5, 1), ('running', 'signal', 5, 1),
                ('idle', 'supply', 5, 2), ('running', 'supply', 5, 2),
                ('idle', 'isolation', 5, 3), ('running', 'isolation', 5, 3),
                ('idle', 'watchdog', 5, 4), ('running', 'watchdog', 5, 4),
                ('running', 'data', 5, 5), ('blocked', 'shutdown', 0, 6),
                ('blocked', 'shutdown', 0, 6)]
    if len(records) != len(expected):
        raise RuntimeError('Incomplete guard history')
    count = re.search(rb' trips=([1-9][0-9]{0,9})$', records[0])
    if not count or int(count[1]) + expected[-1][3] > 0xffffffff:
        raise RuntimeError('Invalid initial trip counter for this scenario')
    first = int(count[1])
    for record, (state, reason, phase, delta) in zip(records, expected):
        if record != f'Guest guard={state} last={reason} phase={phase} trips={first + delta}'.encode():
            raise RuntimeError('Incorrect trip count or stale guard history')
    print('Verified first fault, phase, trip counts and persistent restart block.')


BOARD_BEGIN = b'Guest verified IRQ preflight shutdown and blocked restart after unconfirmed power off.'
BOARD_RESULT = b'board=v1 refused=9 attached=3 halts=3 retained=7 released=1'
IRQ_FORMAT = b'Guest evidence: gmac=v5 calmap=v1 opttrace=v1 omd=v1'
CLEAN_FORMAT = IRQ_FORMAT + b' rxclean=v1'
ALLOC_FORMAT = IRQ_FORMAT + b' rxclean=v2'
SID_FORMAT = ALLOC_FORMAT + b' sidgate=v2'
RX_FORMAT = SID_FORMAT + b' rxfeedback=v1'
TX_FORMAT = RX_FORMAT + b' txfeedback=v1'
# Older captures kept the original gmac=v5 prefix as checks were added.
DIGEST_FORMAT = TX_FORMAT.replace(b'gmac=v5', b'gmac=v7') + b' console=sha256'
EARLY_DATA_FORMAT = DIGEST_FORMAT + b' datafeedback=v1'
DATA_FORMAT = DIGEST_FORMAT + b' datafeedback=v2'
DRAIN_FORMAT = DATA_FORMAT + b' queuedrain=v1'
STOP_FORMAT = DRAIN_FORMAT.replace(b'gmac=v7', b'gmac=v8') + b' irqstop=v1'
GEM_FORMAT = STOP_FORMAT + b' gemwindow=v1'
TCP_FORMAT = GEM_FORMAT + b' tcpacct=v1'
LAN_FORMAT = TCP_FORMAT + b' lanhttps=v1'
# The guest without status bits that no source gives to the chip. Two rows
# about those bits ended with it, so this format does not extend the last one.
CAPTURE_FORMAT = (b'Guest evidence: gmac=v9 calmap=v1 opttrace=v1 omd=v2 rxclean=v2 sidgate=v3 rxkept=v1 txstream=v1 '
                  b'console=sha256 datafeedback=v3 queuedrain=v2 irqstop=v1 gemwindow=v1 tcpacct=v1 lanhttps=v1')
DIGEST_VERSIONS = (CAPTURE_FORMAT, LAN_FORMAT, TCP_FORMAT, GEM_FORMAT, STOP_FORMAT, DRAIN_FORMAT, DATA_FORMAT, EARLY_DATA_FORMAT, DIGEST_FORMAT)


def includes(version, first):
    """Digest formats are listed newest first, with cumulative evidence."""
    return version in DIGEST_VERSIONS and DIGEST_VERSIONS.index(version) <= DIGEST_VERSIONS.index(first)


def image_stamp(crc):
    return b'RAM CRC32 ' + crc.encode('ascii') + b' | load/entry 0x81000000 | Linux 0x80100000'


def capture_header(crc, console, version=CAPTURE_FORMAT):
    name = os.fsencode(console.absolute())
    if b'\n' in name or b'\r' in name:
        raise ValueError('Invalid console path')
    return version + b'\n' + image_stamp(crc) + b'\nGuest log during test: ' + name + b'\n'


def console_stamp(output):
    return f'Guest console bytes={len(output)} sha256={hashlib.sha256(output).hexdigest()}\n'.encode('ascii')


@contextmanager
def guest_console(lab, crc, capture=None):
    """Keep the original header and finish it before any guest exports."""
    folder = lab if capture is None else capture
    console = (folder / 'console.log').absolute()
    prefix = capture_header(crc, console)
    if capture is not None:
        # Reserve the entire pair before boot. A previous or concurrent
        # run owns its directory even if the guest did not finish.
        capture.mkdir(mode=0o700)
    with (folder / 'host.log').open('xb') as header, console.open('x+b') as log:
        header.write(prefix)
        header.flush()
        try:
            yield log
        finally:
            # Read the descriptor QEMU wrote, not a newly resolved path.
            # Even a partial run keeps its bytes for diagnosis. Replay
            # still requires a successful shutdown and all guest checks.
            log.seek(0)
            header.write(console_stamp(log.read()))


def run_guest(lab, *, gmac=None, scheduler=None, endpoints=None, omci=None, descriptors=None,
              signal_record=None, gem_record=None, capture=None, ipoe=False, native_tools=False):
    crc = None if ipoe else offline.report()['crc32']
    kernel = os.environ.get('UF_GUEST_KERNEL', os.uname().release)
    if not re.fullmatch(r'[A-Za-z0-9._+-]+', kernel):
        raise ValueError('Expected a local kernel release name')
    module = lab/'module'
    module.mkdir()
    for source in ('rtl9607c_onu.c', 'onu_identity.h', 'onu_activation.h', 'onu_storage.h', 'rtl8290_profile.h',
                   'rtl8290_status.c', 'rtl8290_status.h', 'vm/guest_status_bus.h',
                   'rtl9607c_controller.c', 'rtl9607c_controller.h', 'rtl9607c_rxtx.c', 'rtl9607c_irq.c',
                   'onu_activation.c', 'rtl9607c_gpon.h', 'rtl9607c_data.h', 'rtl9607c_dma.h',
                   'rtl9607c_tables.c', 'rtl9607c_qmap.h', 'vm/guest_qmap.h', 'vm/guest_workqueue.h',
                   'rtl9607c_gem.h', 'rtl9607c_management.h', 'vm/guest_management.h',
                   'rtl9607c_ploam.h', 'rtl9607c_keys.h', 'rtl9607c_oam.h', 'rtl9607c_channel.h', 'rtl9607c_service.h', 'rtl9607c_mib.h', 'rtl9607c_bridge.h', 'rtl9607c_links.h',
                   'rtl9607c_pm.h', 'rtl9607c_actions.h', 'rtl9607c_ani.h',
                   'reset_writer.c', 'reset_writer.h', 'reset_flow.h',
                   'rtl9607c_lane.c', 'rtl9607c_lane.h', 'rtl9607c_mac.h', 'rtl9607c_serdes.h',
                   'rtl9607c_uplink.c', 'rtl9607c_uplink.h', 'vm/guest_uplink.h',
                   'rtl9607c_ponip.c', 'rtl9607c_ponip.h', 'vm/guest_ponip.h',
                   'rtl9607c_fiber.c', 'rtl9607c_fiber.h', 'rtl8290_start.h', 'vm/guest_fiber.h',
                   'rtl9607c_receiver.c', 'rtl9607c_receiver.h', 'rtl9607c_regs.c',
                   'rtl9607c_ufwifi.c', 'rtl9607c_ufwifi.h', 'vm/guest_ufwifi.h',
                   'rtl9607c_provision.c', 'rtl9607c_provision.h', 'rtl9607c_plan.h', 'rtl9607c_offers.h', 'vm/guest_plan.h',
                   'rtl9607c_session.c', 'rtl9607c_session.h', 'vm/guest_session.h',
                   'vm/fixture.c', 'vm/tables.h', 'vm/guest_dma.h', 'vm/guest_lane.h', 'vm/guest_data_feedback.h',
                   'vm/guest_mib.h', 'vm/guest_mib_values.h', 'vm/guest_descriptors.h',
                   'rtl8290_calibration.h', 'rtl8290_transceiver.h', 'vm/calibration_map.h',
                   'rtl9607c_board.c', 'rtl9607c_board.h', 'vm/guest_board.h',
                   'vm/guest_calibration.h', 'vm/guest_signal.h',
                   'vm/guest_rx_irq.h', 'rtl9607c_rx_irq.h', 'rtl9607c_gmac_irq.h', 'rtl9607c_gmac_rx.h',
                   'vm/guest_rx_ring.h', 'rtl9607c_rx_ring.h',
                   'vm/guest_rx_gate.h', 'rtl9607c_rx_gate.h', 'rtl9607c_rx2.h', 'rtl9607c_rx2.c',
                   'vm/guest_rx2.h', 'rtl9607c_omcc_gate.h', 'rtl9607c_data_feedback.h',
                   'rtl9607c_queues.h', 'rtl9607c_drain.h', 'vm/guest_pon.h',
                   'vm/guest_activation.h', 'vm/guest_keys.h', 'vm/guest_oam.h', 'vm/guest_cut.h', 'vm/guest_vlan.h', 'vm/guest_data.h', 'vm/guest_ingress.h',
                   'vm/guest_shared.h', 'vm/guest_gpio.h', 'rtl9607c_supply_gpio.h'):
        shutil.copy((TESTS if source.startswith('vm/') else HERE)/source, module)
    run('patch', '--batch', '--fuzz=0', module/'rtl9607c_onu.c', input=(HERE/'onu-management.patch').read_bytes())
    if ipoe:
        for name in ('onu-ipoe.patch', 'onu-receive.patch'):
            run('patch', '--batch', '--fuzz=0', module/'rtl9607c_onu.c', input=(HERE/name).read_bytes())
        router_controller(module)
        run('patch', '--batch', '--fuzz=0', '-d', module, '-p1', input=(HERE/'ready-retry.patch').read_bytes())
    with (module/'rtl9607c_onu.c').open('a') as source:
        source.write('\n#include "guest_management.h"\n')
    # Synthetic inputs only. Test the actual kernel zlib/CRC32 path too.
    fake = bytearray(1600)
    fake[0], fake[256], fake[512], fake[513] = 7, 8, 125, 9
    fake[1346:1349] = b'xyz'
    nodes = {'eu_dir': link(), 'eu_file': inode(fake)}
    fake[1348] ^= 1
    nodes['eu_other'] = inode(fake)
    (module/'eu_nodes.h').write_text(''.join(
        'static const u8 ' + name + '[] = {' + ','.join(map(str, buf)) + '};\n'
        for name, buf in nodes.items()))
    (module/'Makefile').write_text('obj-m += onu_lab.o\nonu_lab-y := fixture.o rtl9607c_controller.o rtl9607c_regs.o '
                                  'rtl9607c_irq.o rtl9607c_rxtx.o rtl9607c_onu.o rtl9607c_tables.o '
                                  'rtl9607c_rx2.o rtl9607c_board.o rtl9607c_session.o rtl9607c_provision.o rtl9607c_ufwifi.o rtl9607c_uplink.o rtl9607c_ponip.o rtl9607c_fiber.o rtl8290_status.o rtl9607c_lane.o rtl9607c_receiver.o '
                                  'reset_writer.o onu_activation.o\n'
                                  'CFLAGS_rtl8290_status.o += -DUF_STATUS_GUEST\n'
                                  'CFLAGS_rtl9607c_rxtx.o += -include $(src)/guest_workqueue.h\n')
    run('make', '-s', '-C', f'/lib/modules/{kernel}/build', f'M={module}', 'modules')

    root = lab/'root'
    for directory in ('dev', 'proc', 'sys', 'bin', 'tmp', 'mips'):
        (root/directory).mkdir(parents=True)
    run('cc', *INCLUDES, '-Os', '-Wall', '-Werror', '-o', root/'init', TESTS/'vm/init.c')
    run('cc', *INCLUDES, '-Os', '-Wall', '-Werror', '-o', root/'traffic', TESTS/'vm/traffic.c')
    run('cc', *INCLUDES, '-Os', '-Wall', '-Wextra', '-Werror', '-o', root/'ip-test', TESTS/'vm/ip.c', '-lssl', '-lcrypto')
    run('cc', *INCLUDES, '-Os', '-Wall', '-Wextra', '-Werror', '-o', root/'uf-route', HERE/'uf-route.c')
    # QEMU user mode cannot translate the nested VLAN netlink attributes
    # between a big-endian MIPS ip applet and a little-endian guest kernel.
    # Use a native cat for the many sysfs reads in the worker as well.
    utilities = ['ip', 'cat']
    # A fresh nested MIPS emulator per helper can consume an entire
    # simulated lease on slow hosts. Keep ash, sh and udhcpc on MIPS.
    helpers = ['tr', 'awk', 'grep', 'mkdir', 'mv', 'rm', 'sleep']
    if ipoe:
        helpers.extend(('rmdir', 'ln', 'readlink', 'mktemp'))
    if native_tools:
        utilities.extend(helpers)
        print('Using native guest utilities with the packaged MIPS shell and udhcpc.', flush=True)
    for name in utilities:
        path = shutil.which(name)
        if not path:
            raise RuntimeError(f'Missing guest utility: {name}')
        shutil.copy(path, root/'bin'/name)
    libs = run('ldd', root/'init', root/'ip-test', *(root/'bin'/name for name in utilities),
               stdout=subprocess.PIPE, text=True).stdout
    for name in dict.fromkeys(re.findall(r'(/[^\s]+) \(0x', libs)):
        dest = root/name.lstrip('/')
        dest.parent.mkdir(exist_ok=True, parents=True)
        shutil.copy(name, dest)
    (root/'bin/cat').rename(root/'bin/real-cat')
    for tool in ['cat', 'ash', 'udhcpc'] + ([] if native_tools else helpers):
        (root/'bin'/tool).symlink_to('/init')
    guest_link_modules(root, kernel)
    extract_tools(root/'mips', web=True)
    (root/'www').mkdir()
    (root/'mips/index.html').rename(root/'www/index.html')
    if ipoe:
        (root/'bin/sh').symlink_to('/init')
        (root/'bin/uf-lease').symlink_to('/init')
        (root/'usr/bin').mkdir(parents=True)
        (root/'mips/uf-ipoe').rename(root/'usr/bin/uf-ipoe')
        (root/'tmp/resolv.conf.d').mkdir()
        (root/'tmp/resolv.conf.d/resolv.conf.auto').touch()
        (root/'tmp/resolv.conf').symlink_to('/tmp/resolv.conf.d/resolv.conf.auto')
        (root/'etc').mkdir()
        (root/'etc/resolv.conf').symlink_to('/tmp/resolv.conf')
    shutil.copy(os.environ['UF_QEMU_MIPS'], root/'qemu')
    for path in (module/'onu_lab.ko', TESTS/'vm/verify.sh', HERE/'uf-gpon'):
        shutil.copy(path, root)
    if ipoe:
        (root/'mips/uf-vlans').rename(root/'vlans')
    else:
        shutil.copy(HERE.parent/'luci/vlans', root)

    archive = lab/'initramfs.cpio'
    entries = ''.join(str(f.relative_to(root))+'\n' for f in root.rglob('*'))
    with archive.open('wb') as dest:
        run('cpio', '-o', '-H', 'newc', '--owner=0:0', cwd=root, input=entries.encode(), stdout=dest)
    # These sessions have no baseline capture header or replay exports.
    with ((lab/'console.log').open('x+b') if ipoe else guest_console(lab, crc, capture)) as log:
        print(f'Guest log during test: {log.name}', flush=True)
        try:
            run('qemu-system-x86_64', '-machine', 'pc,accel=tcg', '-cpu', 'max',
                '-m', '512M', '-smp', '2', '-nographic', '-nodefaults', '-serial', 'stdio',
                '-nic', 'none', '-no-reboot', '-kernel', f'/boot/vmlinuz-{kernel}',
                '-initrd', archive, '-append', 'console=ttyS0 loglevel=5 rdinit=/init panic=-1',
                # Allow for nested MIPS emulation and the full DHCP timers
                # on slower hosts. Protocol and device deadlines are unchanged.
                timeout=1350 if ipoe else 900, stdin=subprocess.DEVNULL, stdout=log)
        finally:
            log.seek(0)
            output = log.read()
            print(output.decode(errors='replace'))
    check_shutdown(output)
    if ipoe:
        check_lease_timer(output, require_client=True)
        check_ipoe(output)
        check_bindings(output)
        check_dma(output, current=True)
        check_data(output)
        check_ingress(output)
        check_rx_failover(output)
        check_status_bus(output)
        check_calibration(output)
        check_supply_gpio(output)
        return
    check_data_feedback(output, CAPTURE_FORMAT)
    if output.splitlines().count(b'Guest verified the owner of the whole line.') != 1:
        raise ValueError('The owner of the line did not complete')
    check_irq_stop(output, CAPTURE_FORMAT)
    gmac_history.check_stream(output)
    check_board(output)
    check_sid_gate(output)
    check_rx_clean(output, CAPTURE_FORMAT)
    check_gem_version(output, CAPTURE_FORMAT)
    check_tcp_version(output, CAPTURE_FORMAT)
    check_management_version(output, CAPTURE_FORMAT)
    return validated_exports(output, crc, gmac=gmac, scheduler=scheduler, endpoints=endpoints,
                             omci=omci, descriptors=descriptors, signal_record=signal_record,
                             gem_record=gem_record, require_current=True)


def emit_export(path, data, verify):
    """In verification mode, never create a missing export or repair a mismatch."""
    if verify:
        if offline.read_local(path, limit=len(data)) != data:
            raise ValueError('Export differs from the checked guest capture')
    else:
        with path.open('xb') as result:
            result.write(data)


def session_exports(trials, traffic, queues, *, recovery_path=None, traffic_path=None, queue_path=None,
                    verify_exports=False):
    if recovery_path is not None:
        recovery = io.BytesIO()
        save_recoveries(recovery, trials)
        emit_export(recovery_path, recovery.getvalue(), verify_exports)
    if traffic_path is not None:
        emit_export(traffic_path, traffic, verify_exports)
    if queue_path is not None:
        emit_export(queue_path, queues, verify_exports)


def validated_exports(output, crc, *, gmac=None, scheduler=None, endpoints=None, omci=None,
                      descriptors=None, signal_record=None, gem_record=None, require_current=False, verify_exports=False):
    trials, traffic, stats = check_guest(output)
    if require_current or b'calmap=' in output or b'Guest checking the calibration banks' in output:
        check_calibration(output)
    if require_current or gmac_history.has_irq_owner(output):
        check_irq_owner(output)
    if any(trial['crc32'] != crc for trial in trials):
        raise RuntimeError('The image changed while running the guest')
    queues = queue_capture(output, crc)
    if gem_record is not None or gem_history.lines(output):
        route = gem_history.guest_route(crc)
        timed_gem = gem_history.export(output, crc, trials, traffic, route)
        print('Verified three timed engine readbacks between route retirement and renewed traffic.')
    schedule = scheduler_history.export(output, crc) if scheduler is not None else None
    matrix = omci_history.export(output, crc) if omci is not None else None
    if require_current or descriptors is not None or descriptor_history.present(output):
        words = descriptor_history.export(output, crc, json.loads(queues, object_pairs_hook=offline.unique))
        print('Verified 84 RX and 84 TX descriptors against the OMCI plan and management SID.')
    if require_current or signal_record is not None or signal_history.present(output):
        recovery = io.BytesIO()
        save_recoveries(recovery, trials)
        trace = signal_history.export(output, crc, traffic, recovery.getvalue())
        print('Verified 13 LOS recovery events and five superframes against the traffic and recovery records.')
    if gmac is not None:
        emit_export(gmac, gmac_history.export(output, crc), verify_exports)
    if scheduler is not None:
        emit_export(scheduler, schedule, verify_exports)
    if endpoints is not None:
        emit_export(endpoints, stats, verify_exports)
    if omci is not None:
        emit_export(omci, matrix, verify_exports)
    if descriptors is not None:
        emit_export(descriptors, words, verify_exports)
    if signal_record is not None:
        emit_export(signal_record, trace, verify_exports)
    if gem_record is not None:
        emit_export(gem_record, timed_gem, verify_exports)
    return trials, traffic, queues


def check_ipoe_dns(lines, ifindex, dev=b'pon0.600'):
    """Match the source address check to the simultaneous kernel route lookups."""
    paths = [row for row in lines if row.startswith(b'Path DNS ')]
    routes = [row for row in lines if row.startswith(b'fib=v1 active ')]
    dns = re.fullmatch(rb'Path DNS ' + re.escape(dev) + rb' stamp_ns=([1-9][0-9]{0,18}) source=ok '
                       rb'ifindex=([1-9][0-9]*) management=unreachable',
                       paths[0] if len(paths) == 1 else b'')
    if not dns or int(dns[2]) != ifindex or routes != [
            b'fib=v1 active ' + dev + b' stamp_ns=' + dns[1] + b' index=' + dns[2] +
            b' peer=direct dns=gateway mgmt=separate lookups=8']:
        raise ValueError('IPoE DNS did not use the active route')
    return int(dns[1])


def check_ipoe_path(lines, idle, previous, previous_closed):
    """Compare the two base devices with the driver's DMA and ingress counts."""
    def one(prefix):
        values = [row[len(prefix):] for row in lines if row.startswith(prefix)]
        if len(values) != 1:
            raise ValueError(f'Expected one IPoE observation for {prefix!r}')
        return values[0]

    binding = one(b'Path before binding=')
    session, service = offline.parse_binding(b'binding=' + binding)
    if (binding != one(b'Path after binding=') or
            session['generation'] <= previous or service['encrypted'] is None):
        raise ValueError('Changed or reused IPoE binding')
    ready = dict(idle, generation=session['generation'], allowed=1)
    active = dict(ready, up=1, carrier=1, ipv4=1)
    cause = one(b'IPoE begin ')
    retired = b'IPoE waiting ' if cause == b'watchdog' else b'IPoE stopped '
    if (offline.parse_wan(one(b'IPoE ready ')) != ready or
            offline.parse_wan(one(b'IPoE active ')) != active or
            offline.parse_wan(one(b'Guest WAN ')) != active or
            offline.parse_wan(one(retired)) != idle or
            offline.wan_issues(active, session, service)):
        raise ValueError('Inconsistent IPoE WAN or grant')
    dns_stamp = check_ipoe_dns(lines, active['ifindex'])
    outage = re.fullmatch(rb'([a-z]+) start_ns=([1-9][0-9]{0,18}) closed_ns=([1-9][0-9]{0,18})',
                          one(b'Path outage '))
    if (not outage or outage[1] != cause or int(outage[3]) <= int(outage[2])
            or one(b'fib=v1 withdrawn ') != cause + b' closed_ns=' + outage[3] +
            b' peer=absent dns=absent lookups=8'):
        raise ValueError('IPoE withdrawal does not match the service outage')

    def counters(phase, group):
        field = group.encode() + b'='
        raw = one(b'Path ' + phase + b' ' + field)
        return offline._counters(group, (field + raw).decode('ascii'))

    tx, rx = counters(b'before', 'data'), counters(b'before', 'ingress')
    after = counters(b'after', 'data')
    up = after['completed'] - tx['completed']
    down = counters(b'after', 'ingress')['accepted'] - rx['accepted']
    if (min(up, down) <= 0 or tx['pending'] or tx['posted'] != tx['completed'] + tx['discarded']
            or after != dict(tx, posted=tx['posted'] + up, completed=tx['completed'] + up)
            or counters(b'after', 'ingress') != dict(rx, accepted=rx['accepted'] + down)):
        raise ValueError('Unaccounted IPoE descriptors or ingress errors')

    def endpoint(phase, dev):
        raw = one(b'endpoint=v1 ' + phase + b' pon0.600 ' + dev + b' ')
        match = endpoint_history.COUNTERS.fullmatch(raw)
        if not match:
            raise ValueError('Malformed IPoE endpoint')
        return tuple(map(int, match.groups()))

    for dev, received, sent in ((b'pon0', down, up), (b'ufwan0', up, down)):
        index, r, t, *errors, begin = endpoint(b'before', dev)
        *totals, end = endpoint(b'after', dev)
        if (totals != [index, r + received, t + sent, *errors] or
                not previous_closed < begin < dns_stamp < end < int(outage[2])):
            raise ValueError('IPoE interface counters disagree with DMA')
    return session['generation'], up, down, int(outage[3])


def check_ipoe(output):
    lines = output.splitlines()
    events = [i for i, row in enumerate(lines) if row.startswith((b'IPoE ', b'uf-ipoe:'))]
    if len(events) != 3 + 4 * 8 or b'IP test line ' in output:
        raise ValueError('Incomplete IPoE lifecycle')
    start, rejected, stopped = (lines[i] for i in events[:3])
    idle = offline.parse_wan(start.removeprefix(b'IPoE idle '))
    if (not start.startswith(b'IPoE idle ') or not idle['ifindex']
            or any(value != 0 for key, value in idle.items() if key != 'ifindex')
            or rejected != b'uf-ipoe: Requires a live O5 service with verified GEM settings and an unambiguous authorized handoff (600).'
            or stopped != start.replace(b'IPoE idle ', b'IPoE stopped ')):
        raise ValueError('IPoE did not refuse the inactive VLAN')
    alt = [i for i, row in enumerate(lines) if row.startswith(b'Handoff ')]
    if len(alt) != 6 or not events[2] < alt[0] < alt[-1] < events[3]:
        raise ValueError('Incomplete alternative IPoE handoff sequence')
    pending = [i for i, row in enumerate(lines) if row.startswith(b'First grant ')]
    initial = [i for i in range(alt[1]) if lines[i].startswith(b'Guest binding ')]
    if (len(pending) != 1 or len(initial) != 1 or not alt[0] < pending[0] < initial[0]
            or lines[initial[0]] != b'Guest binding ' + (EXAMPLES/'onu.status').read_bytes().rstrip()
            or lines[pending[0]] != b'First grant pending on pon0 without DHCP or routes.'):
        raise ValueError('Missing passive wait before the first IPoE authorization')
    parent = None
    for dev, (begin, active, done) in ((b'pon0', alt[:3]), (b'pon0.303', alt[3:])):
        start = re.fullmatch(rb'Handoff begin ' + re.escape(dev) + rb' parent=([1-9][0-9]*)', lines[begin])
        live = re.fullmatch(rb'Handoff active ' + re.escape(dev) + rb' index=([1-9][0-9]*)', lines[active])
        if (not start or not live or (parent is not None and parent != start[1])
                or (start[1] == live[1]) != (dev == b'pon0')
                or idle['ifindex'] in (int(start[1]), int(live[1]))
                or lines[done] != b'Handoff verified ' + dev + b' DHCP DNS TCP cleanup'):
            raise ValueError('Inconsistent IPoE handoff or interface')
        parent = start[1]
        check_ipoe_dns(lines[active:done], int(live[1]), dev)
    print('Verified DHCP, DNS, TCP and cleanup on native pon0 and a temporary VLAN 303.')
    generation = closed_ns = 0
    for n, cause in enumerate((b'los', b'supply', b'isolation', b'watchdog')):
        window = events[3 + n*8:11 + n*8]
        begin, ready, lease, active, passed, failure, closed, end = (lines[i] for i in window)
        expected = (b'uf-ipoe: GPON service or VLAN changed.', stopped)
        if cause == b'watchdog':
            expected = (b'uf-ipoe: Waiting for a newer GPON grant.',
                        stopped.replace(b'IPoE stopped ', b'IPoE waiting '))
        if (begin != b'IPoE begin ' + cause or not ready.startswith(b'IPoE ready ')
                or lease != b'uf-ipoe: IPv4 lease, default route and DNS installed on pon0.600.'
                or not active.startswith(b'IPoE active ')
                or passed != b'IPoE default route verified: DHCP, UDP 1472, DNS and TCP 32768 each way.'
                or (failure, closed) != expected
                or end != b'IPoE withdrawal verified: WAN closed, lease cleared, DNS restored, LAN preserved.'):
            raise ValueError('Unexpected IPoE client or withdrawal sequence')
        generation, up, down, closed_ns = check_ipoe_path(lines[window[0]:window[-1]], idle, generation, closed_ns)
        print(f'Verified IPoE generation {generation} through {cause.decode()} withdrawal '
              f'with {up} TX and {down} RX frames.')
    resumed = [i for i, row in enumerate(lines) if row.startswith(b'Reconnect ')]
    grants = [i for i, row in enumerate(lines) if row.startswith(b'Recovery watchdog after onu ')]
    if len(resumed) != 4 or len(grants) != 1 or not events[-1] < grants[0] < resumed[0]:
        raise ValueError('Missing or misplaced IPoE reconnection')
    session, service = offline.parse_binding(lines[grants[0]].removeprefix(b'Recovery watchdog after onu '))
    discover, active, quiet, done = (lines[i] for i in resumed)
    grant = dict(idle, generation=session['generation'], allowed=1)
    live = dict(grant, up=1, carrier=1, ipv4=1)
    if (session['generation'] <= generation or service['encrypted'] is None
            or offline.wan_issues(live, session, service)
            or offline.parse_wan(discover.removeprefix(b'Reconnect discover ')) != dict(live, ipv4=0)
            or offline.parse_wan(active.removeprefix(b'Reconnect active ')) != live
            or check_ipoe_dns(lines[resumed[1]:resumed[2]], live['ifindex']) <= closed_ns
            or offline.parse_wan(quiet.removeprefix(b'Reconnect stopped ')) != grant
            or done != b'Reconnect verified: same supervisor, fresh DHCP address and DNS, TCP and clean stop.'):
        raise ValueError('IPoE failed to reconnect on the new grant')
    print(f"Verified automatic DHCP reconnection on generation {grant['generation']} and explicit shutdown.")


def check_shutdown(output):
    if b'UF_ONU_VM_FAILED' in output:
        events = lease_client_events(output)
        if 'lost' in events and 'renewed' not in events and 'obtained' not in events:
            before = events[:events.index('lost')]
            raise RuntimeError('Guest failed before shutdown: DHCP lease lost before first renewal '
                               f'({before.count("unicast")} unicast, {before.count("broadcast")} broadcast)')
        if (events[:2] == ['bound', 'unicast'] and set(events[2:]) <= {'unicast', 'broadcast'}
                and b'recv(fd, &msg, sizeof(msg), MSG_TRUNC) == sizeof(msg)' in output
                and b'ip: Resource temporarily unavailable' in output):
            raise RuntimeError('Guest timed out waiting for the first DHCP renewal callback '
                               f'({events.count("unicast")} unicast, {events.count("broadcast")} broadcast)')
        raise RuntimeError('Guest reported a failed test before shutdown')
    if (output.splitlines().count(b'UF_ONU_VM_OK') != 1
            or not re.search(rb'(?m)^UF_ONU_VM_OK\r?\n(?:\[ *[0-9.]+\] )?reboot: Power down\r?\n?\Z',
                             output)):
        raise RuntimeError('Missing a single completed guest shutdown')


def capture_version(raw, crc, console, output):
    """Verify the host record and return the required guest checks."""
    if raw.startswith((DIGEST_FORMAT, b'Guest evidence: gmac=v8', b'Guest evidence: gmac=v9')):
        version = raw.partition(b'\n')[0]
        if version not in DIGEST_VERSIONS:
            raise RuntimeError('Host log has an unknown capture format')
        if raw != capture_header(crc, console, version) + console_stamp(output):
            raise RuntimeError('Host log does not match the original console bytes, path or image')
        return version

    # Earlier versions only recorded a path and the RAM CRC. Never
    # interpret a misplaced or incomplete new record as a legacy one.
    lines = raw.splitlines()
    boot = b'Guest log during test: '
    image = b'RAM CRC32 '
    stamp = image_stamp(crc)
    versions = [line for line in lines if line.startswith(b'Guest evidence')]
    if any(row.startswith(b'Guest console') for row in lines):
        raise RuntimeError('Host log has a console digest without a matching format')
    if (not lines or lines[-1] != boot + os.fsencode(console.absolute())
            or sum(row.startswith(boot) for row in lines) != 1
            or [row for row in lines if row.startswith(image)] != [stamp]
            or (versions and (versions not in ([TX_FORMAT], [RX_FORMAT], [SID_FORMAT], [ALLOC_FORMAT],
                                               [CLEAN_FORMAT], [IRQ_FORMAT])
                               or len(lines) != 3))
            or lines[-2] != stamp):
        raise RuntimeError('Host log does not match the original console and current image')
    return versions[0] if versions else None


def replay_guest(header, console, *, gmac=None, scheduler=None, endpoints=None, omci=None,
                 descriptors=None, signal_record=None, gem_record=None, verify_exports=False):
    """Recover a finished guest after an interrupted host export.

    Only read explicitly supplied paths. The host log identifies the
    original console and the image, never a path to open automatically.
    """
    crc = offline.report()['crc32']
    raw = offline.read_local(header)
    output = offline.read_local(console, limit=offline.CONSOLE_LIMIT)
    version = capture_version(raw, crc, console, output)
    check_shutdown(output)
    if gem_record is not None and not includes(version, GEM_FORMAT):
        raise RuntimeError('This capture predates timed GEM readback')
    check_data_feedback(output, version)
    check_irq_stop(output, version)
    recorded_version = version
    if version == CAPTURE_FORMAT:
        gmac_history.check_stream(output)
    elif gmac_history.has_stream(output):
        raise RuntimeError('Stream and ring 2 observations without a matching header')
    elif version in DIGEST_VERSIONS:
        version = TX_FORMAT
    if version == TX_FORMAT:
        gmac_history.check_tx_feedback(output)
    elif gmac_history.has_tx_feedback(output):
        raise RuntimeError('OMCC TX feedback without a matching header')
    if version in (TX_FORMAT, RX_FORMAT):
        gmac_history.check_feedback(output)
    elif gmac_history.has_feedback(output):
        raise RuntimeError('RX2 feedback without a matching header')
    if version in (CAPTURE_FORMAT, TX_FORMAT, RX_FORMAT, SID_FORMAT):
        check_sid_gate(output)
    elif b'sidgate=' in output or b'Guest checking management SID' in output:
        raise RuntimeError('Management SID record without a matching header')
    if (version in (CAPTURE_FORMAT, TX_FORMAT, RX_FORMAT, SID_FORMAT, ALLOC_FORMAT, CLEAN_FORMAT)
            or b'rxclean=' in output or b'Guest checking inactive RX2' in output):
        check_rx_clean(output, version)
    check_gem_version(output, recorded_version)
    check_tcp_version(output, recorded_version)
    check_management_version(output, recorded_version)
    return validated_exports(output, crc, gmac=gmac, scheduler=scheduler,
                             endpoints=endpoints, omci=omci, descriptors=descriptors,
                             signal_record=signal_record, gem_record=gem_record, require_current=version is not None,
                             verify_exports=verify_exports)


def check_supply_gpio(output):
    rows = [line for line in output.splitlines() if line.startswith(b'gpio=')]
    row = re.fullmatch(rb'gpio=v2 latched=1 refused=12 on=([1-9]\d{0,9}) off=([1-9]\d{0,9}) '
                       rb'holds=([1-9]\d{0,9}) power_samples=([1-9]\d{0,9}) '
                       rb'inhibit_samples=([1-9]\d{0,9})', rows[0]) if len(rows) == 1 else None
    if not row:
        raise RuntimeError('Missing or ambiguous guest GPIO observations')
    on, off, holds, power, inhibit = map(int, row.groups())
    if (max(on, off, holds, power, inhibit) >= 2**32 or on != off or on < 87 or
            holds < off or power <= on + off or inhibit <= holds):
        raise RuntimeError('Incomplete supply GPIO cycle or feedback history')
    print(f'Guest GPIO verified {on} power cycles and {holds} inhibit requests through Linux gpiolib.')


def check_queue_map(output):
    _, (writes, opened, _, restored) = scheduler_history.check_guest(output)
    print(f'Guest scheduler verified {writes} writes, {opened} opens and {restored} restorations.')


def check_summary(output, result, before, after):
    """A single exact summary must appear between its two known checkpoints."""
    rows = output.splitlines()
    key = result.partition(b'=')[0]
    if [line for line in rows if line.startswith(key + b'=')] != [result]:
        raise RuntimeError(f'Incomplete {key.decode()} checks')
    pos = rows.index(result)
    if not pos or rows[pos-1:pos+2] != [before, result, after]:
        raise RuntimeError(f'Misplaced {key.decode()} summary')


def check_route_cli(output):
    before = b'Guest pon0 IP passed: ARP, UDP 1472 and TCP 32768 bytes each way.'
    result = b'routecli=v1 direct=1 gateway=1 refused=5'
    after = next((line for line in output.splitlines() if line.startswith(b'wan=')), None)
    check_summary(output, result, before, after)


def check_gem_status(output):
    result = b'gemstatus=v1 pairs=60 queues=24 words=8 timestamps=6'
    before = b'Guest verified 60 GEM observation faults, missing reader and live state change.'
    after = b'Guest accepted all four live idle combinations and rejected 121 queue readback faults.'
    check_summary(output, result, before, after)
    print('Verified paired GEM status and 38 failures without partial observations.')


def check_receiver(output):
    result = b'receiver=v1 feedback=14 changed=8 polarity=1 threaded=3 polled=3'
    before = b'Guest verified RX publication, six layout faults and LOS and LOF shutdown.'
    after = b'Guest rejected 192 shared and 11 dedicated RX preparation faults, preserving simultaneous LAN IRQs.'
    check_summary(output, result, before, after)
    print('Verified 23 receiver vetoes and six transient alarms with the LAN latch preserved.')


def check_lane_guard(output):
    result = b'laneguard=v1 clock=7 assert=7 release=7 final=7 state=1'
    before = b'Guest verified supply feedback, guarded lane initialization and seven startup faults.'
    after = b'Guest verified startup deadline, idle supply and inhibit loss and pre-IRQ retirement.'
    check_summary(output, result, before, after)
    print('Verified 28 reset interlock faults and rejection of non-standby completion.')


def check_rx_ops(output):
    before = b'Guest verified GMAC RX preparation and service status through shutdown.'
    after = b'Guest verified GMAC TX stop and wake, failed doorbell, late reclaim and conduit shutdown.'
    stream = gmac_history.has_stream(output)
    tx = scheduler_history.result_rows(stream)[1]
    ops = gmac_history.KEPT_RX_OPS if stream else gmac_history.RX_OPS
    check_summary(output, tx, before, ops)
    check_summary(output, ops, tx, after)
    print(f'Verified 29 OMCC TX admission cycles, six aborted openings and {"three" if stream else "two"} retained claims.')
    print('Verified RX2 controller adapter, 20 invalid setups, 24 stale calls, 36 blocked attaches and four recoveries.')


def check_data_feedback(output, version):
    rows = [row for row in output.splitlines() if row.startswith(b'datafeedback=')]
    _, _, engine, drained = scheduler_history.result_rows(version == CAPTURE_FORMAT)
    expected = [engine] if includes(version, DATA_FORMAT) else []
    if version == EARLY_DATA_FORMAT:
        expected = [scheduler_history.EARLY_FEEDBACK]
    if rows != expected:
        raise RuntimeError('Data engine feedback does not match capture version')
    drains = [row for row in output.splitlines() if row.startswith(b'queuedrain=')]
    if drains != ([drained] if includes(version, DRAIN_FORMAT) else []):
        raise RuntimeError('Queue drain does not match capture version')


def check_irq_stop(output, version):
    rows = [row for row in output.splitlines() if row.startswith(b'irqstop=')]
    if rows != ([gmac_history.IRQ_STOP] if includes(version, STOP_FORMAT) else []):
        raise RuntimeError('GMAC stop does not match capture version')


def check_gem_version(output, version):
    rows = gem_history.lines(output)
    if len(rows) != (3 if includes(version, GEM_FORMAT) else 0):
        raise RuntimeError('GEM windows do not match capture version')
    if rows:
        lines = output.splitlines()
        marker = scheduler_history.OWNER_END
        if lines.count(marker) != 1 or lines[lines.index(marker)+1:lines.index(marker)+4] != rows:
            raise RuntimeError('GEM windows outside the scheduler report')


def check_tcp_version(output, version):
    count = sum(line.startswith(b'tcpacct=') for line in output.splitlines())
    if count != (len(traffic_report.PATHS) if includes(version, TCP_FORMAT) else 0):
        raise RuntimeError('TCP measurements do not match capture version')


def check_management_version(output, version):
    records = endpoint_history._management_windows(output)
    if bool(records) != includes(version, LAN_FORMAT):
        raise RuntimeError('Wired management evidence does not match capture version')


def check_queue_owner(output):
    before, result, after = scheduler_history.OWNER_BEGIN, scheduler_history.OWNER_RESULT, scheduler_history.OWNER_END
    _, _, engine, drained = scheduler_history.result_rows(gmac_history.has_stream(output))
    if b'queuedrain=' in output:
        check_summary(output, drained, engine, after)
        after = drained
        print('Verified three bounded queue drains, ten waits and one return to busy.')
    if b'datafeedback=' in output:
        sample = scheduler_history.EARLY_FEEDBACK if scheduler_history.EARLY_FEEDBACK in output else engine
        check_summary(output, sample, result, after)
        after = sample
        print('Verified 48 queue and 48 GEM refusals across three dual-SID data engine recoveries.')
        if sample == engine:
            print('Verified 48 live and 48 stopped data engine states before releasing the three grants.')
    check_summary(output, result, before, after)
    print('Verified 24 invalid scheduler profiles, seven stale requests and four returned reservations.')


def check_status_bus(output):
    """The virtual client must have completed its ownership checks before teardown."""
    before = BOARD_BEGIN
    if b'board=' in output:
        check_board(output)
        before = BOARD_RESULT
    storage = gmac_history.KEPT_STORAGE if gmac_history.has_stream(output) else gmac_history.STORAGE
    check_summary(output, gmac_history.STATUS_BUS, before, storage)
    print('Verified exclusive virtual status client, three releases and two blocked removals.')


def check_board(output):
    check_summary(output, BOARD_RESULT, BOARD_BEGIN, gmac_history.STATUS_BUS)
    print('Verified three recoveries through the joined transceiver, RX2 and controller, and nine refused joins.')


def check_sid_gate(output):
    before, after = scheduler_history.SID_BEGIN, scheduler_history.SID_END
    result = scheduler_history.result_rows(gmac_history.has_stream(output))[0]
    check_summary(output, result, before, after)
    if output.splitlines().count(before) != 1 or output.splitlines().count(after) != 1:
        raise RuntimeError('Ambiguous management SID checkpoints')
    print(f'Verified {29 if gmac_history.has_stream(output) else 30} SID gate cycles and 203 data commands preserving the management bit.')


def check_rx_clean(output, version=None):
    before = b'Guest checking inactive RX2 memory.'
    current = version in (CAPTURE_FORMAT, TX_FORMAT, RX_FORMAT, SID_FORMAT, ALLOC_FORMAT) or (
        version is None and b'rxclean=v2 ' in output)
    result = (b'rxclean=v2 bind=10 attach=10 release=10 cold=8 replaced=18 reused=2 stale=15'
              if current else b'rxclean=v1 bind=10 attach=10 release=10')
    if version == IRQ_FORMAT:
        raise RuntimeError('Unexpected RX2 memory record for the original IRQ capture')
    check_summary(output, result, before, gmac_history.IRQ_BEGIN)
    if output.splitlines().count(before) != 1 or output.splitlines().count(gmac_history.IRQ_BEGIN) != 1:
        raise RuntimeError('Ambiguous RX2 memory checkpoints')
    print('Verified 30 refused RX2 handoffs with residual metadata, descriptors or buffers.')
    if current:
        print('Verified eight cold failures, 18 replaced allocations, two reuses and 15 stale queue calls.')


def check_irq_owner(output):
    gmac_history.check_irq_owner(output)
    print('Verified two GMAC IRQ registrations, one foreign action and 11 stale operations.')


def check_calibration(output):
    before = b'Guest checking the calibration banks after shutdown.'
    after = b'Guest verified IRQ preflight shutdown and blocked restart after unconfirmed power off.'
    result = b'calmap=v1 spans=8 faults=14 writes=52 reads=312 sent=640 received=3840 senses=730'
    check_summary(output, result, before, after)
    if output.splitlines().count(before) != 1 or output.splitlines().count(after) != 1:
        raise RuntimeError('Ambiguous calibration checkpoints')
    print('Verified 14 calibration faults, 52 volatile writes and 312 reads with 730 interlock checks.')


def check_guest(output):
    if (b'UF_ONU_VM_OK' not in output.splitlines()
            or b'Guest pon0 RX/TX verified' not in output
            or b'Guest detected VLAN 600 only on the active data stream.' not in output
            or b'Expired service blocked.' not in output
            or b'Controller events verified.' not in output
            or b'Guest verified supply feedback, guarded lane initialization and seven startup faults.' not in output
            or b'Guest verified startup deadline, idle supply and inhibit loss and pre-IRQ retirement.' not in output
            or b'Guest verified CPU-PON isolation, DMA fencing, frame wrap, stall and reverse counter.' not in output
            or b'Guest verified RX publication, six layout faults and LOS and LOF shutdown.' not in output
            or output.count(b'Guest rejected 192 shared and 11 dedicated RX preparation faults, preserving simultaneous LAN IRQs.') != 1
            or output.count(b'Guest verified VLAN admission on RX and TX and rejected stacked tags.') != 2
            or output.count(b'verified MTU, routed DNS, route removal and management isolation.') != 11
            or b'Guest verified 4096 switch VLAN rows, five port checks, 20 bus faults and LAN resync.' not in output
            or b'Guest verified VLAN rollback before publication, after publication and on renewal.' not in output
            or b'Guest fenced late data DMA across SID reuse, OMCI reservation and TX faults.' not in output
            or output.count(b'Guest rejected missing descriptors, trap, wrong destination, reserve buffers and oversize RX.') != 2
            or b'Guest drained shared RX across SID reuse, one gap, a copper frame and two damaged descriptors.' not in output
            or b'Guest retired the unauthorized switch path and restored VLAN 600 after a new O5 grant.' not in output
            or b'Guest verified bounded reservation retries, expiry and automatic recovery.' not in output
            or b'Guest GTC verified activation, O5 management, allocation and GEM provisioning.' not in output
            or b'Guest verified both baseline OMCI replies and independent priority retries.' not in output
            or b'Guest GTC reactivated with the edited serial and rejected stale grants.' not in output
            or b'Guest verified two distinct serial templates, 13 FIFO messages and registration batch.' not in output
            or b'Guest verified table programming and rollback on a changed assignment.' not in output
            or b'Guest verified OMCI deletion, stale retry rejection and service restoration.' not in output
            or b'Guest verified Auto, bench lockout and MIB discovery.' not in output
            or b'Guest verified extended OMCI over DMA, 1980-byte RX, retries and MIC rejection.' not in output
            or b'Guest verified the dedicated OMCC stream, isolation and fourteen scheduled replies.' not in output
            or output.count(b'Guest pon0 IP passed: ARP, UDP 1472 and TCP 32768 bytes each way.') != 2
            or output.count(b'Guest pon0.600 IP passed: ARP, UDP 1472 and TCP 32768 bytes each way.') != 8
            or b'Guest verified O5 supply feedback loss with pending DMA and VLAN recovery.' not in output
            or b'Guest verified O5 recovery after LOS, fresh OMCI provisioning and stale DMA rejection.' not in output
            or b'Guest verified data GEM drift stops the service and retires the binding.' not in output
            or b'Guest verified conflicting encryption, RX publication drift and TX refresh drift.' not in output
            or b'Guest verified 60 GEM observation faults, missing reader and live state change.' not in output
            or b'Guest accepted all four live idle combinations and rejected 121 queue readback faults.' not in output
            or b'Guest rejected four unauthorized routes, three incorrect leases and 39 gated faults.' not in output
            or b'Guest verified native IPv4 and independent residual blocks on VIDs 0, 202, 303 and 4083.' not in output
            or b'Guest pon0.303 IP passed: ARP, UDP 1472 and TCP 32768 bytes each way.' not in output
            or b'Guest verified VLAN learning, manual coexistence and withdrawal.' not in output
            or b'Guest kept PON VLANs outside the bridge and rejected reserved and stacked links.' not in output
            or b'Guest preserved the manually replaced VLAN during withdrawal.' not in output
            or b'Guest closed two active VLANs during OMCI reprovisioning.' not in output
            or output.count(b'Guest VLAN 600 lost its route and stopped forwarding on LOS.') != 1
            or output.count(b'Guest VLAN 600 lost its route and stopped forwarding on supply loss.') != 1
            or output.count(b'Guest VLAN 600 lost its route and stopped forwarding on isolation loss.') != 1
            or output.count(b'Guest VLAN 600 lost its route and stopped forwarding on supervision timeout.') != 1
            or b'Guest rejected 24 post-reset faults before O2 and two supervision timeouts in O2.' not in output
            or b'Guest rejected 25 OMCC faults before and after ACK, mid-word expiry, nine gate faults and seven live faults.' not in output
            or output.count(b'Guest rejected four transient RX layout faults around an OMCI Set without posting a reply.') != 1
            or b'Guest rejected 159 altered TX returns each for data and OMCC and verified intact controls.' not in output
            or b'Guest rejected 64 shared GMAC read faults, a missing reader and seven DMA layout faults.' not in output
            or output.count(b'Guest rejected three invalid timing limits and four supply faults before calibration.') != 1
            or output.count(b'Guest rejected 192 GMAC read faults across three startup checks before O2.') != 1
            or output.count(b'Guest stopped at five lane and reset deadlines without retry or implicit release.') != 1
            or output.count(b'Guest rejected seven stale DMA states before reset without reclaiming them.') != 1
            or output.count(b'Guest verified optical cutoff before NAPI removal during all four outages.') != 1
            or output.count(b'Guest verified deferred isolation audit under RTNL and shutdown on the first completed pass.') != 1
            or b'Guest rejected four I2C bindings, seven busy segments, four short stages and 24 invalid SMBus completions.' not in output
            or b'Guest blocked data and OMCC before O5 watchdog cleanup and restored VLAN 600.' not in output
            or b'Guest closed pon0 on withdrawal through the controller FIFO.' not in output
            or b'Guest verified OMCC queue wrap, backpressure and pending RX/TX retirement.' not in output
            or b'Guest verified mixed Ethernet and OMCI DMA mapping, ordered reclaim and cancellation.' not in output
            or b'Guest verified OMCI capacity under LAN load and LAN continuity across OMCI detachment.' not in output
            or b'Guest verified seven urgent ACKs and blocked retry after a full queue.' not in output
            or b'Guest verified threaded GTC IRQ, automatic serial slot and hardware request history.' not in output
            or b'Guest retired failed, late and missing OMCC TX completions.' not in output
            or b'Guest verified OMCI DMA RX budget, stalled revision, address and end marker faults.' not in output
            or b'Guest verified NAPI RX saturation, masked wait, rescheduling and fault shutdown.' not in output
            or b'Guest verified simultaneous GMAC and LAN IRQs, two unmask races and five source faults.' not in output
            or b'Guest verified GMAC RX preparation and service status through shutdown.' not in output
            or b'Guest verified GMAC TX stop and wake, failed doorbell, late reclaim and conduit shutdown.' not in output
            or b'Guest verified IRQ preflight shutdown and blocked restart after unconfirmed power off.' not in output
            or b'Guest verified RTL8290 SMBus reads, pre-start drift and eight bus failures.' not in output
            or b'Guest retired all 24 IRQ and activation faults including five TX inhibit failures.' not in output
            or b'Guest verified eight TO1 boundaries and five GPON interrupt route faults.' not in output
            or b'Guest entered O5 after three withheld GPON interrupts and rejected duplicate delivery.' not in output
            or any(s in output for s in (b'WARNING: CPU:', b'BUG:', b'Oops:', b'Kernel panic'))):
        raise RuntimeError('Guest verification failed')
    check_route_cli(output)
    check_gem_status(output)
    check_receiver(output)
    check_lane_guard(output)
    check_rx_ops(output)
    check_queue_owner(output)
    check_status_bus(output)
    check_supply_gpio(output)
    check_queue_map(output)
    irq, fences, ring, admission, owner, *_ = gmac_history.check_summary(output)
    if b'irqstop=' in output:
        print('Verified three IRQ releases, two GMAC stops and a fresh RX2 claim on reopen.')
    refused, retained, preopen, conflicts, rebound = owner
    print(f'Guest RX2 verified {refused} binding refusals, {retained} retained allocations, '
          f'{preopen} rejected openings, {conflicts} conflicts and {rebound} rebind.')
    enabled, _, _, ack, shared, _ = irq
    _, bases, samples = ring
    opens, injected, closes = admission
    print(f'Guest GMAC confirmed {opens} RX2 opens and {closes} closes, including '
          f'{injected} preexisting test streams. Six admission faults stopped service.')
    print(f'Guest GMAC verified {enabled} enable cycles and {ack} selective ACKs, '
          f'{shared} with LAN pending through Linux regmap.')
    print(f'Guest GMAC confirmed {fences} RX fences and retained six allocations '
          'on a failed second sample.')
    print(f'Guest GMAC ring 2 verified {bases} base writes, {samples} layout samples '
          f'and retention after {22 if gmac_history.has_stream(output) else 26} failed accesses '
          'and two unexpected cursor advances.')
    check_bindings(output)
    leases = check_dhcp(output)
    check_lease_timer(output, require_client=b'sidgate=' in output)
    check_cutover(output)
    check_guard(output)
    check_dma(output)
    check_data(output)
    check_ingress(output)
    check_rx_failover(output)
    check_gtc(output)
    check_paths(output)
    trials = check_recovery(output, leases)
    omci_history.export(output, trials[-1]['crc32'])
    print('Verified 42 OMCI transactions, 42 identical replies to retries and eight MIB changes.')
    traffic, endpoints = checked_traffic(output, trials)
    return trials, traffic, endpoints


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ipoe', action='store_true',
                        help='Test the internet client against the virtual ONU driver only')
    parser.add_argument('--native-tools', action='store_true',
                        help='With --ipoe, use native file and text utilities inside the guest on slow hosts')
    parser.add_argument('--recoveries', type=Path, metavar='ZIP',
                        help='Save the four checked QEMU recovery records in a new ZIP')
    parser.add_argument('--traffic', type=Path, metavar='JSON',
                        help='Save checked measurements in a new JSON file for offline.py --traffic')
    parser.add_argument('--queues', type=Path, metavar='JSON',
                        help='Save the virtual queue reservation and six readbacks for offline.py --queues')
    parser.add_argument('--gmac', type=Path, metavar='TXT',
                        help='Save the checked virtual GMAC admission, IRQ, fence and ring counters only')
    parser.add_argument('--scheduler', type=Path, metavar='TXT',
                        help='Save the four service checkpoints and final virtual queue register counts')
    parser.add_argument('--endpoints', type=Path, metavar='TXT',
                        help='Save Linux interface counters matched to the virtual traffic JSON')
    parser.add_argument('--omci', type=Path, metavar='CSV',
                        help='Save validated per-request OMCI metadata and DMA counts without frame data')
    parser.add_argument('--descriptors', type=Path, metavar='JSON',
                        help='Save guest GMAC control words for offline.py --omci-descriptors')
    parser.add_argument('--signal', type=Path, metavar='JSON',
                        help='Save the LOS interrupt, cutoff, activation and service recovery timeline')
    parser.add_argument('--gem', type=Path, metavar='JSON',
                        help='Save the three engine readback intervals matched to traffic and recoveries')
    logs = parser.add_mutually_exclusive_group()
    logs.add_argument('--capture', type=Path, metavar='DIR',
                      help='Keep host.log and console.log in a new private directory for local replay')
    logs.add_argument('--replay', type=Path, nargs=2, metavar=('HOST', 'CONSOLE'),
                      help='Recheck an interrupted export using its host header and original complete guest log')
    parser.add_argument('--verify-exports', action='store_true',
                        help='With --replay, compare the specified existing exports byte for byte without writing')
    args = parser.parse_args()
    paths = [p for p in (args.recoveries, args.traffic, args.queues, args.gmac, args.scheduler,
                         args.endpoints, args.omci, args.descriptors, args.signal, args.gem, args.capture)
             if p is not None]
    if args.native_tools and not args.ipoe:
        parser.error('--native-tools requires --ipoe')
    if args.ipoe:
        if paths or args.replay or args.verify_exports:
            parser.error('--ipoe cannot be combined with baseline captures, replay or exports')
        with tempfile.TemporaryDirectory() as directory:
            run_guest(Path(directory), ipoe=True, native_tools=args.native_tools)
        raise SystemExit(0)
    if args.verify_exports:
        if not args.replay or not paths:
            parser.error('--verify-exports requires --replay and at least one export path')
        if (any(p.is_symlink() or not p.is_file() for p in paths)
                or len({p.resolve() for p in paths}) != len(paths)):
            parser.error('Choose distinct existing export files')
    elif (any(p.exists() or p.is_symlink() or not p.parent.is_dir() for p in paths)
          or len({p.resolve() for p in paths}) != len(paths)):
        parser.error('Choose distinct new output paths in existing directories')
    if args.replay:
        try:
            trials, traffic, queues = replay_guest(*args.replay, gmac=args.gmac, scheduler=args.scheduler,
                                                   endpoints=args.endpoints, omci=args.omci,
                                                   descriptors=args.descriptors, signal_record=args.signal,
                                                   gem_record=args.gem, verify_exports=args.verify_exports)
            session_exports(trials, traffic, queues, recovery_path=args.recoveries, traffic_path=args.traffic,
                            queue_path=args.queues, verify_exports=args.verify_exports)
        except (OSError, RuntimeError, ValueError, KeyError, IndexError, StopIteration, OverflowError):
            parser.error('Cannot verify this guest capture or its exports against the host header and current image')
        if args.verify_exports:
            print(f'Verified {len(paths)} existing exports byte for byte against the original guest capture.')
    else:
        with tempfile.TemporaryDirectory() as directory:
            trials, traffic, queues = run_guest(Path(directory), gmac=args.gmac, scheduler=args.scheduler,
                                                endpoints=args.endpoints, omci=args.omci,
                                                descriptors=args.descriptors, signal_record=args.signal,
                                                gem_record=args.gem, capture=args.capture)
        session_exports(trials, traffic, queues, recovery_path=args.recoveries, traffic_path=args.traffic,
                        queue_path=args.queues)
