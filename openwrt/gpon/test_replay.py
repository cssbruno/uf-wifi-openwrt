"""Recovery after host interruption. No kernel, emulation or board needed."""
from pathlib import Path
from contextlib import redirect_stdout
from io import StringIO
from itertools import permutations
import hashlib
import json
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import test_vm
import queue_profile


class IpoeTests(unittest.TestCase):
    def trace(self):
        def wan(generation=0, active=0):
            return (f'wan=v2 vid=600 ifindex=7 generation={generation} allowed={int(bool(generation))} '
                    f'up={active} carrier={active} ipv4={active} stale=0')

        rows = ['IPoE idle ' + wan(),
                'uf-ipoe: Requires a live O5 service with known encryption and an unambiguous authorized handoff (600).',
                'IPoE stopped ' + wan()]
        template = (test_vm.HERE/'exemplo-onu.txt').read_text().strip()
        for dev, index in [('pon0', 6), ('pon0.303', 12)]:
            rows.append(f'Handoff begin {dev} parent=6')
            if dev == 'pon0':
                rows.append('First grant pending on pon0 without DHCP or routes.')
                rows.append('Guest binding ' + template)
            rows.extend([f'Handoff active {dev} index={index}',
                         f'fib=v1 active {dev} stamp_ns=5 index={index} peer=direct dns=gateway mgmt=separate lookups=8',
                         f'Path DNS {dev} stamp_ns=5 source=ok ifindex={index} management=unreachable',
                         f'Handoff verified {dev} DHCP DNS TCP cleanup'])
        for generation, cause in enumerate(('los', 'supply', 'isolation', 'watchdog'), 11):
            binding = template.replace('generation=9', f'generation={generation}')
            rows.extend(['IPoE begin ' + cause, 'IPoE ready ' + wan(generation)])
            for phase, n in (('before', 0), ('after', 1)):
                if n:
                    rows.extend(['uf-ipoe: IPv4 lease, default route and DNS installed on pon0.600.',
                                 'IPoE active ' + wan(generation, 1),
                                 'fib=v1 active pon0.600 stamp_ns=30 index=7 peer=direct dns=gateway mgmt=separate lookups=8',
                                 'Path DNS pon0.600 stamp_ns=30 source=ok ifindex=7 management=unreachable',
                                 'Guest WAN ' + wan(generation, 1)])
                rows.extend([f'Path {phase} {binding}',
                             f'Path {phase} data=v1 posted={20*n} completed={20*n} discarded=0 pending=0 busy=0 faults=0',
                             f'Path {phase} ingress=v1 accepted={15*n} stale=0 inactive=0 rejected=0'])
                for dev, index, rx, tx in (('pon0', 6, 15, 20), ('ufwan0', 4, 20, 15)):
                    rows.append(f'endpoint=v1 {phase} pon0.600 {dev} index={index} rx={rx*n} tx={tx*n} '
                                f'rx_errors=0 tx_errors=0 rx_dropped=0 tx_dropped=0 ns={10+n*30+index}')
            watch = cause == 'watchdog'
            rows.extend(['IPoE default route verified: DHCP, UDP 1472, DNS and TCP 32768 each way.',
                         f'fib=v1 withdrawn {cause} closed_ns=60 peer=absent dns=absent lookups=8',
                         f'Path outage {cause} start_ns=50 closed_ns=60',
                         'uf-ipoe: Waiting for a newer GPON grant.' if watch else 'uf-ipoe: GPON service or VLAN changed.',
                         ('IPoE waiting ' if watch else 'IPoE stopped ') + wan(),
                         'IPoE withdrawal verified: WAN closed, lease cleared, DNS restored, LAN preserved.'])
        rows.extend(['Recovery watchdog depois onu ' + template.replace('generation=9', 'generation=15'),
                     'Reconnect discover ' + wan(15, 1).replace('ipv4=1', 'ipv4=0'),
                     'Reconnect active ' + wan(15, 1),
                     'fib=v1 active pon0.600 stamp_ns=70 index=7 peer=direct dns=gateway mgmt=separate lookups=8',
                     'Path DNS pon0.600 stamp_ns=70 source=ok ifindex=7 management=unreachable',
                     'Reconnect stopped ' + wan(15),
                     'Reconnect verified: same supervisor, fresh DHCP address and DNS, TCP and clean stop.'])
        return ('\r\n'.join(rows) + '\r\n').encode()

    def test_supervisor(self):
        data = self.trace()
        with redirect_stdout(StringIO()):
            test_vm.check_ipoe(data)
            for old, new in ((b'IPoE begin los', b'IPoE begin supply'), (b'IPoE stopped', b'missing'),
                             (b'IPoE active', b'IPoE active\nIPoE active'), (b'ifindex=7', b'ifindex=8'),
                             (b'generation=11', b'generation=10'), (b'ipv4=1', b'ipv4=0'),
                             (b'completed=20', b'completed=19'), (b'accepted=15', b'accepted=16'),
                             (b'rx=20', b'rx=21'), (b'tx_dropped=0', b'tx_dropped=1'),
                             (b'source=ok', b'source=bad'), (b'ns=16', b'ns=31'),
                             (b'start_ns=50', b'start_ns=45'), (b'closed_ns=60', b'closed_ns=61'),
                             (b'outage los', b'outage supply'), (b'peer=absent', b'peer=direct'),
                             (b'lease cleared', b'lease left')):
                with self.subTest(old=old), self.assertRaises(ValueError):
                    test_vm.check_ipoe(data.replace(old, new, 1))

    def test_handoffs(self):
        trace = self.trace()
        for old, new in ((b'Handoff begin pon0.303 parent=6', b'Handoff begin pon0.303 parent=8'),
                         (b'First grant pending', b'missing'),
                         (b'First grant pending', b'First grant early\nFirst grant pending'),
                         (b'Guest binding ', b'missing '),
                         (b'generation=9 estado=5', b'generation=9 estado=4'),
                         (b'Handoff active pon0 index=6', b'Handoff active pon0 index=7'),
                         (b'Path DNS pon0.303', b'Path DNS pon0.600'), (b'ifindex=12', b'ifindex=6'),
                         (b'index=12', b'index=6'), (b'DHCP DNS TCP cleanup', b'DHCP only'),
                         (b'Handoff verified pon0 ', b'missing ')):
            with self.subTest(old=old), redirect_stdout(StringIO()), self.assertRaises(ValueError):
                test_vm.check_ipoe(trace.replace(old, new))

    def test_reconnect(self):
        trace = self.trace()
        changes = [(b'IPoE waiting ', b'IPoE stopped '), (b'Waiting for a newer', b'Lost'),
                   (b'generation=15', b'generation=14'), (b'Reconnect discover', b'Reconnect active'),
                   (b'Reconnect active wan=v2 vid=600 ifindex=7', b'Reconnect active wan=v2 vid=600 ifindex=9'),
                   (b'generation=15 estado=5', b'generation=15 estado=4'),
                   (b'stamp_ns=70', b'stamp_ns=60'), (b'stamp_ns=70 index=7', b'stamp_ns=70 index=9'),
                   (b'stamp_ns=70 source=ok', b'stamp_ns=70 source=wrong'),
                   (b'Reconnect stopped ', b'missing '), (b'Reconnect verified:', b'Reconnect failed:')]
        for old, new in changes:
            with self.subTest(old=old), redirect_stdout(StringIO()), self.assertRaises(ValueError):
                test_vm.check_ipoe(trace.replace(old, new))


class ReplayTests(unittest.TestCase):
    def endpoint_fixture(self):
        # Synthetic interface totals on the existing, fixed traffic timeline.
        traffic = (test_vm.HERE/'exemplo-trafego.json').read_bytes()
        doc = json.loads(traffic)
        crc = doc['crc32']
        report, issues = test_vm.offline.compare_traffic(traffic, crc)
        self.assertFalse(issues)
        paths = test_vm.traffic_report.decode(doc)
        def fallback(phase):
            return f'fallback=v1 phase={phase} peer=refused dns=refused restored=2'

        def dns(path, stamp, index):
            return [f'fib=v1 active {path} stamp_ns={stamp} index={index} '
                    'peer=direct dns=gateway mgmt=separate lookups=8',
                    f'Path DNS {path} stamp_ns={stamp} source=ok ifindex={index} management=unreachable']

        out = ['Guest kept PON VLANs outside the bridge and rejected reserved and stacked links.',
               fallback('initial')]
        up, down = 13, 37
        for sample, row in zip(paths, report['rodadas'], strict=True):
            path = sample['dev']
            out.append('Path before ' + sample['before']['ingress'])
            for phase in ('before', 'after'):
                if phase == 'after':
                    up += row['descritores_tx']
                    down += row['quadros_rx']
                    out.extend(['Transferring MTU', 'Path ready ' + path, *dns(path, *sample['dns'][0])])
                    stamp = sample['dns'][0][0] + 1
                else:
                    stamp = sample['ready'] - 2
                for name, index, rx, tx in [('pon0', paths[0]['index'], down, up),
                                            ('ufwan0', 4, up+20, down+10)]:
                    out.append(f'endpoint=v1 {phase} {path} {name} index={index} rx={rx} tx={tx} '
                               f'rx_errors=0 tx_errors=0 rx_dropped=8 tx_dropped=1 ns={stamp}')
                    stamp += 1
            out.append('Path after ' + sample['after']['onu'])
            for reply in sample['dns'][1:]:
                out.extend(dns(path, *reply))
            if sample['fault']:
                cause = sample['fault']
                name = 'los' if cause == 'signal' else cause
                out.extend([f"fib=v1 withdrawn {name} closed_ns={sample['closed']} peer=absent dns=absent lookups=8",
                            f"Path outage {name} start_ns={sample['start']} closed_ns={sample['closed']}",
                            f'Recovery {cause} durante onu binding=unavailable', fallback(cause)])
        return ('\r\n'.join(out) + '\r\n').encode(), crc, traffic, report

    def test_endpoint_replay(self):
        output, crc, traffic, report = self.endpoint_fixture()
        history = test_vm.endpoint_history
        raw = history.export(output, crc, traffic, report)
        self.assertEqual(len(raw.splitlines()), 68)
        old = b'\n'.join(raw.splitlines()[:45]).replace(b'endpoints=v2', b'endpoints=v1') + b'\n'
        self.assertEqual(history.read_export(old, crc, traffic), history.read_export(raw, crc, traffic))
        with self.assertRaises(ValueError):
            history.read_export(old.replace(b'endpoints=v1', b'endpoints=v2'), crc, traffic)
        self.assertEqual(history.read_export(raw, crc, traffic),
                         [(s['descritores_tx'], s['quadros_rx']) for s in report['rodadas']])
        for bad in [raw[:-1], raw + b'\n', raw.replace(b'\n', b'\r\n'), raw.replace(b'qemu', b'board'),
                    raw.replace(b'v1', b'v2', 1), raw.replace(b'ufwan0', b'pon0', 1)]:
            with self.assertRaises(ValueError):
                history.read_export(bad, crc, traffic)
        for version, data in [('00000000', traffic), (crc, traffic+b' ')]:
            with self.assertRaises(ValueError):
                history.read_export(raw, version, data)
        trials = [{'crc32': '1234abcd'}]
        dest = self.guest.parent/'endpoints.txt'
        with patch.object(test_vm, 'check_guest', return_value=(trials, traffic, raw)), \
                patch.object(test_vm, 'queue_capture', return_value=b'queues'):
            test_vm.replay_guest(self.host, self.guest, endpoints=dest)
            self.assertEqual(dest.read_bytes(), raw)
            with self.assertRaises(FileExistsError):
                test_vm.replay_guest(self.host, self.guest, endpoints=dest)

    def test_tcp_record_positions(self):
        tcp = test_vm.endpoint_history.tcp_history
        line = b'tcpacct=v1 placeholder\r\n'
        block = b'Path duplex tcp example\r\n' + line + b'fib=v1 active example\r\n'
        output = block * 11
        test_vm.check_tcp_version(output, test_vm.CAPTURE_FORMAT)
        self.assertEqual(tcp.extract(output), [line.strip()] * 11)
        test_vm.check_tcp_version(b'', test_vm.GEM_FORMAT)
        with self.assertRaisesRegex(RuntimeError, 'TCP measurements'):
            test_vm.check_tcp_version(output, test_vm.GEM_FORMAT)
        for bad in (line + output, output.replace(line, b'', 1), b''):
            with self.assertRaisesRegex(RuntimeError, 'TCP measurements'):
                test_vm.check_tcp_version(bad, test_vm.CAPTURE_FORMAT)
        for bad in (output.replace(line, b'skip\n'+line, 1), output.replace(line, line+b'skip\n', 1),
                    output.replace(line, b'', 1), output + line):
            with self.assertRaises(ValueError):
                tcp.extract(bad)

    def tcp_fixture(self):
        base = test_vm.HERE.parent
        crc = '21d1b9a1'
        raw, traffic, series = [(base/f'TCP-{suffix}-{crc}.{ext}').read_bytes()
                                for suffix, ext in (('PONTAS', 'txt'), ('TRAFEGO', 'json'), ('RETOMADAS', 'zip'))]
        return raw, crc, traffic, series

    def test_tcp_joint_history(self):
        raw, crc, traffic, series = self.tcp_fixture()
        history = test_vm.endpoint_history
        results = []
        totals = history.read_export(raw, crc, traffic, series, tcp=results)
        self.assertEqual(len(results), 44)
        for i, sample in enumerate(results):
            self.assertEqual(sample['rodada'], 1+i//4)
            self.assertEqual(sample['fase'], 'simultanea' if i % 4 >= 2 else 'sequencial')
            self.assertEqual(sample['sentido'], 'descida' if i%2 else 'subida')
            size = 131072 if i%4 >= 2 else 32768
            self.assertEqual(sample['bytes_confirmados'], size)
            self.assertEqual(sample['bytes_recebidos'], size)
            self.assertEqual(sample['bytes_enviados']-sample['bytes_retransmitidos'], size)
            self.assertEqual(sample['kbit_s_uteis'], size*8_000_000//sample['duracao_carga_ns'])
        prior = b'\n'.join(raw.splitlines()[:-11]).replace(b'endpoints=v5', b'endpoints=v4') + b'\n'
        before = []
        self.assertEqual(history.read_export(prior, crc, traffic, series, tcp=before), totals)
        self.assertFalse(before)
        for broken in (prior.replace(b'endpoints=v4', b'endpoints=v5'), raw.replace(b'endpoints=v5', b'endpoints=v4'),
                       raw.replace(b'tcpacct=v1', b'tcpacct=v2', 1), raw.replace(b'begin=', b'begin=0', 1)):
            with self.assertRaises(ValueError):
                history.read_export(broken, crc, traffic, series, tcp=before)
            self.assertFalse(before)
        for mixed in ((traffic+b' ', series), (traffic, (test_vm.HERE.parent/f'QEMU-{crc}.zip').read_bytes())):
            with self.assertRaises(ValueError):
                history.read_export(raw, crc, *mixed)

    def test_tcp_limits_and_retransmission(self):
        raw, crc, traffic, series = self.tcp_fixture()
        history = test_vm.endpoint_history
        tcp = history.tcp_history
        summary, errors = test_vm.offline.compare_traffic(traffic, crc, series)
        self.assertFalse(errors)
        totals = history.read_export(raw, crc, traffic, series)
        paths = test_vm.traffic_report.decode(json.loads(traffic))
        rows = raw.splitlines()[-11:]
        for i, (row, path) in enumerate(zip(rows, paths, strict=True)):
            tokens = row.split()
            def check(line):
                return tcp.check(rows[:i]+[line]+rows[i+1:], paths, totals, summary)
            for j, val in ((2, 0), (3, path['ready']), (4, int(tokens[3].split(b'=')[1])+1),
                           (5, path['dns'][0][0])):
                changed = tokens.copy()
                changed[j] = tokens[j].split(b'=')[0]+b'='+str(val).encode()
                with self.assertRaises(ValueError):
                    check(b' '.join(changed))
            for pos in range(6, 10):
                label, values = tokens[pos].split(b'=')
                counts = list(map(int, values.split(b',')))
                def altered(numbers):
                    new = tokens.copy()
                    new[pos] = label+b'='+b','.join(str(n).encode() for n in numbers)
                    return b' '.join(new)
                for k in range(9):
                    bad = counts.copy()
                    bad[k] += 1
                    with self.subTest(round=i, field=label, counter=k), self.assertRaises(ValueError):
                        check(altered(bad))
                bad = counts.copy()
                bad[-2:] = [totals[i][pos%2]]*2
                with self.assertRaisesRegex(ValueError, 'DMA'):
                    check(altered(bad))
                # One repeat seen at both ends. The application still gets
                # the unique payload, and the rate must use that payload.
                change = counts.copy()
                change[0] = change[1] + 100
                change[3:5] = [100, 1]
                change[5:7] = [change[5]+1, change[6]+1]
                change[7:9] = [change[7]+1, change[8]+1]
                result = check(altered(change))[4*i+pos-6]
                self.assertEqual((result['bytes_uteis'], result['bytes_retransmitidos']), (counts[1], 100))
                self.assertEqual(result['kbit_s_uteis'], counts[1]*8_000_000//result['duracao_carga_ns'])

    def test_endpoint_windows(self):
        output, crc, traffic, report = self.endpoint_fixture()
        lines = [line for line in output.splitlines(keepends=True) if line.startswith(b'endpoint=')]
        self.assertEqual(len(lines), 44)
        for i, line in enumerate(lines):
            variants = [b'', line*2, line.replace(b'v1', b'v2'), line.replace(b' ns=', b' ns=0')]
            for field in line.split()[5:-1]:
                key, value = field.split(b'=')
                variants.append(line.replace(field, key + b'=' + str(int(value)+1).encode()))
            for variant in variants:
                with self.subTest(i=i, variant=variant), self.assertRaises(ValueError):
                    test_vm.endpoint_history.export(output.replace(line, variant), crc, traffic, report)
        first = lines[0]
        for bad in (first + output.replace(first, b''), output.replace(first, first.replace(b'rx=37', b'rx=037')),
                    output.replace(first, first.replace(b'rx=37', b'rx=18446744073709551616')),
                    output.replace(b'Path before ingress=', b'missing=', 1),
                    output.replace(lines[2], b'extra\r\n' + lines[2], 1),
                    output.replace(b'Path after binding=', b'missing=', 1)):
            with self.assertRaises(ValueError):
                test_vm.endpoint_history.export(bad, crc, traffic, report)

    def verify_summary(self, check, before, result, after):
        good = before + result + after
        with redirect_stdout(StringIO()):
            check(good)
        version = result.split()[0].partition(b'=')[2]
        malformed = [before + after, result + good, good + result.partition(b'=')[0] + b'=partial',
                     result + after, before + result, result + before + after,
                     before + result + b'other\n' + after,
                     before + result.replace(version, b'v2' if version == b'v1' else b'v1', 1) + after]
        for field in result.strip().split()[1:]:
            malformed.append(good.replace(field, field + b'0'))
        for bad in malformed:
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                check(bad)

    def test_route_cli_history(self):
        before = b'Guest pon0 IP passed: ARP, UDP 1472 and TCP 32768 bytes each way.\r\n'
        result = b'routecli=v1 direct=1 gateway=1 refused=5\r\n'
        after = b'wan=v2 vid=600 ifindex=6 generation=9 allowed=1 up=0 carrier=0 ipv4=0 stale=0\r\n'
        self.verify_summary(test_vm.check_route_cli, before, result, after)

    def test_failover_history(self):
        rows = []
        for n, cause in enumerate(('signal', 'supply', 'isolation', 'watchdog'), 1):
            for phase in ('antes', 'durante', 'depois'):
                stale = n - (phase != 'depois')
                inactive = n - (phase == 'antes')
                rows.append(f'Recovery {cause} {phase} ingress ingress=v1 accepted={n*10} '
                            f'stale={stale} inactive={inactive} rejected=18')
            rows.extend([f'Recovery {cause} depois onu binding=v1 epoch={n}',
                         f'rxfailover=v1 old={n} copper={2*n}'])
        raw = ('\r\n'.join(rows)+'\r\n').encode()
        with redirect_stdout(StringIO()):
            test_vm.check_rx_failover(raw)
        # A single extra arrival in the quiet window is a failure even if
        # both the old-frame discard and the copper count are correct.
        with self.assertRaisesRegex(RuntimeError, 'watchdog recovery .*accepted expected 40, got 41'):
            test_vm.check_rx_failover(raw.replace(b'accepted=40 stale=4', b'accepted=41 stale=4'))
        for line in raw.splitlines(keepends=True):
            variants = [b'', line*2]
            if line.startswith(b'rxfailover='):
                variants.extend([line.replace(b'old=', b'old=0'), line.replace(b'copper=', b'copper=1'),
                                 b'extra\r\n'+line])
            elif b' ingress ' in line:
                variants.append(line.replace(b'stale=', b'stale=9'))
            else:
                variants = [b'', line.replace(b' depois ', b' durante ')]
            for variant in variants:
                with self.subTest(line=line, variant=variant), self.assertRaises((RuntimeError, ValueError)):
                    test_vm.check_rx_failover(raw.replace(line, variant))

    def lan_fixture(self):
        traffic = (test_vm.HERE/'exemplo-trafego.json').read_bytes()
        samples = test_vm.traffic_report.decode(json.loads(traffic))
        group = 0
        lines = []
        for sample in samples:
            cause = sample['fault']
            if not cause:
                continue
            group += 1
            for anchor, stamp in [
                    (f'Recovery {cause} antes onu binding=v1 epoch={group}', sample['ready'] - 10),
                    (f'fallback=v1 phase={cause} peer=refused dns=refused restored=2', sample['closed'] + 1),
                    (f'rxfailover=v1 old={group} copper={2*group}', sample['closed'] + 3)]:
                lines.extend([anchor, f'lanudp=v1 ns={stamp} packets=8+8 bytes=6144+6144 duplicates=0'])
        intervals = [(s['ready'] - 2, s['dns'][0][0] + 2) for s in samples]
        return ('\r\n'.join(lines)+'\r\n').encode(), samples, intervals

    def management_console(self):
        lines = [test_vm.endpoint_history.LAN_GUARD,
                 b'Guest kept PON VLANs outside the bridge and rejected reserved and stacked links.']
        for line in self.lan_fixture()[0].splitlines():
            lines.append(line)
            if line.startswith(b'lanudp='):
                stamp = int(line.split(b'ns=')[1].split()[0]) + 1
                lines.append(f'lanhttps=v1 ns={stamp} tls=verified name=uf-wifi-ram status=200 index=matched'.encode())
        return b'\r\n'.join(lines) + b'\r\n'

    def test_management_history(self):
        history = test_vm.endpoint_history
        prior, crc, traffic, series = self.tcp_fixture()
        web = [history.LAN_GUARD]
        for row in prior.splitlines():
            if row.startswith(b'lanudp='):
                stamp = int(row.split(b'ns=')[1].split()[0])+1
                web.append(f'lanhttps=v1 ns={stamp} tls=verified name=uf-wifi-ram status=200 index=matched'.encode())
        raw = prior.replace(b'endpoints=v5', b'endpoints=v6') + b'\n'.join(web)+b'\n'
        old, new, exchanges = [], [], []
        totals = history.read_export(prior, crc, traffic, series, tcp=old, management=exchanges)
        self.assertFalse(exchanges)
        self.assertEqual(history.read_export(raw, crc, traffic, series, tcp=new, management=exchanges), totals)
        self.assertEqual(old, new)
        self.assertEqual([ns for _, _, ns in exchanges], [1]*12)
        for bad in (raw.replace(b'endpoints=v6', b'endpoints=v5'), prior.replace(b'endpoints=v5', b'endpoints=v6'),
                    raw.replace(b'index=matched', b'index=unknown', 1), raw.replace(b'tcpacct=v1', b'tcpacct=v2', 1),
                    raw.replace(web[-1]+b'\n', b''), raw.replace(web[0], b'')):
            tcp, lan = [], []
            with self.assertRaises(ValueError):
                history.read_export(bad, crc, traffic, series, tcp=tcp, management=lan)
            self.assertFalse(tcp or lan)

    def test_management_console(self):
        history = test_vm.endpoint_history
        raw = self.management_console()
        test_vm.check_management_version(raw, test_vm.CAPTURE_FORMAT)
        test_vm.check_management_version(b'', test_vm.TCP_FORMAT)
        with self.assertRaises(RuntimeError):
            test_vm.check_management_version(b'', test_vm.CAPTURE_FORMAT)
        with self.assertRaises(RuntimeError):
            test_vm.check_management_version(raw, test_vm.TCP_FORMAT)
        guard = history.LAN_GUARD + b'\r\n'
        for bad in (raw[len(guard):], guard+raw, raw.replace(guard, guard+b'unrelated\r\n'),
                    raw.replace(b'denied=96', b'denied=95'), raw.replace(b'lanhttps=', b'other=', 1),
                    raw.replace(b'lanhttps=', b'unrelated\r\nlanhttps=', 1)):
            with self.assertRaises(ValueError):
                history._management_windows(bad)

    def test_management_exchanges(self):
        history = test_vm.endpoint_history
        raw = self.management_console()
        _, samples, intervals = self.lan_fixture()
        lan = history._lan_windows(raw)
        web = history._management_windows(raw)
        result = history._check_lan(lan, samples, intervals, web)
        self.assertEqual([ns for _, _, ns in result], [1]*12)
        for i, line in enumerate(web[1:], 1):
            stamp = lan[i-1].split(b'ns=')[1].split()[0]
            for bad in (line.replace(b'tls=verified', b'tls=unknown'), line.replace(b'uf-wifi-ram', b'wrong'),
                        line.replace(b'200 ', b'404 '), line.replace(b'matched', b'other'),
                        line.replace(str(int(stamp)+1).encode(), stamp), web[i-1]):
                with self.assertRaises(ValueError):
                    history._check_lan(lan, samples, intervals, web[:i] + [bad] + web[i+1:])

    def test_lan_position(self):
        output, samples, intervals = self.lan_fixture()
        history = test_vm.endpoint_history
        rows = history._lan_windows(output)
        self.assertEqual(len(rows), 12)
        history._check_lan(rows, samples, intervals)
        for line in output.splitlines(keepends=True):
            for variant in (b'', b'unrelated\r\n' + line if line.startswith(b'lanudp=') else b'other\r\n'):
                with self.subTest(line=line, variant=variant), self.assertRaises(ValueError):
                    history._lan_windows(output.replace(line, variant))
        for variant in (output + output, output.replace(b'lanudp=v1', b'lanudp=v2', 1)):
            with self.assertRaises(ValueError):
                history._lan_windows(variant)

    def test_lan_counts_and_clock(self):
        output, samples, intervals = self.lan_fixture()
        history = test_vm.endpoint_history
        rows = history._lan_windows(output)
        faults = [s for s in samples if s['fault']]
        for i, line in enumerate(rows):
            current = faults[i//3]
            stamp = line.split(b'ns=')[1].split()[0]
            bound = str(current['closed'] if i % 3 else current['ready'] - 2).encode()
            for change in (line.replace(stamp, bound), line.replace(b'8+8', b'7+8'),
                           line.replace(b'6144+6144', b'6144+6143'),
                           line.replace(b'duplicates=0', b'duplicates=1'),
                           line.replace(b'ns=', b'ns=0'), rows[i-1]):
                with self.subTest(i=i, change=change), self.assertRaises(ValueError):
                    history._check_lan(rows[:i]+[change]+rows[i+1:], samples, intervals)
        duplicate_clock = rows.copy()
        duplicate_clock[2] = rows[1].replace(b'durante', b'depois')
        for bad in (rows[:-1], rows+rows[:1], duplicate_clock):
            with self.assertRaises(ValueError):
                history._check_lan(bad, samples, intervals)

    def test_route_windows(self):
        output, crc, traffic, report = self.endpoint_fixture()
        history = test_vm.endpoint_history
        raw = history.export(output, crc, traffic, report)
        markers = [s for s in output.splitlines(keepends=True) if s.startswith((b'fib=', b'fallback='))]
        self.assertEqual(len(markers), 23)
        for line in markers:
            for changed in (b'', line*2, line.replace(b'v1', b'v2'), line.replace(b'=8', b'=9')
                            if line.startswith(b'fib=') else line.replace(b'2', b'1')):
                with self.subTest(line=line), self.assertRaises(ValueError):
                    history.export(output.replace(line, changed), crc, traffic, report)
                with self.assertRaises(ValueError):
                    history.read_export(raw.replace(line.strip(), changed.strip() or b'absent'), crc, traffic)
            with self.assertRaises(ValueError):
                history.export(line + output.replace(line, b''), crc, traffic, report)
        for tag in (b'stamp_ns=', b'closed_ns=', b'index=', b'peer=direct', b'dns=gateway', b'mgmt=separate'):
            with self.assertRaises(ValueError):
                history.export(output.replace(tag, tag+b'0', 1), crc, traffic, report)

    def test_gem_status_history(self):
        before = b'Guest verified 60 GEM observation faults, missing reader and live state change.\r\n'
        result = b'gemstatus=v1 pairs=60 queues=24 words=8 timestamps=6\r\n'
        after = b'Guest accepted all four live idle combinations and rejected 121 queue readback faults.\r\n'
        self.verify_summary(test_vm.check_gem_status, before, result, after)

    def test_receiver_history(self):
        before = b'Guest verified RX publication, six layout faults and LOS, LOF and LOM shutdown.\r\n'
        result = b'receiver=v1 feedback=14 changed=8 polarity=1 threaded=3 polled=3\r\n'
        after = b'Guest rejected 192 shared and 11 dedicated RX preparation faults, preserving simultaneous LAN IRQs.\r\n'
        self.verify_summary(test_vm.check_receiver, before, result, after)

    def test_lane_guard_history(self):
        before = b'Guest verified supply feedback, guarded lane initialization and seven startup faults.\r\n'
        result = b'laneguard=v1 clock=7 assert=7 release=7 final=7 state=1\r\n'
        after = b'Guest verified startup deadline, idle supply and inhibit loss and pre-IRQ retirement.\r\n'
        self.verify_summary(test_vm.check_lane_guard, before, result, after)

    def signal_fixture(self):
        sh = test_vm.signal_history
        # Place the restart around rollover of the 30-bit superframe clock.
        base = (1 << 30) * 125000 - 10 * 250000
        steps = ('los', 'ack', 'up', 'down', 'hold', 'off', 'stopped', 'return', 'o2', 'o3', 'o4', 'o5', 'service')
        values = (1025, 1, 0, 1, 1, 0, 2, 1, 2, 3, 4, 5, 12)
        events, lines = [], [sh.BEFORE, b'opttrace=v1 epoch=130 generation=11']
        for i, (name, value) in enumerate(zip(steps, values, strict=True)):
            ns = base + i * 250000
            stamp = ns - 1000 if i in (2, 8, 9, 10, 11) else 0
            frame = stamp // 125000 & 0x3fffffff
            events.append(dict(evento=name, ns=ns, valor=value, amostra_ns=stamp, superquadro=frame))
            lines.append(f'ot {name} {ns} {value} {stamp} {frame}'.encode())
        ref = dict(crc32='1234abcd', trafego_sha256='0'*64, serie_sha256='1'*64, epoch=130,
                   geracao=11, inicio_ns=base-500, retirada_ns=base+1600000, rede_ns=base+3300000)
        return ref, events, b'\r\n'.join([*lines, sh.AFTER, b''])

    def test_signal_events(self):
        sh = test_vm.signal_history
        refs, events, output = self.signal_fixture()
        self.assertTrue(sh.present(output))
        self.assertEqual(sh.capture(output), (130, 11, events))
        raw = sh.compact(dict(formato='v1', origem='qemu', **refs, eventos=events))
        report = sh.verify(raw, '1234abcd', console=output)
        self.assertEqual(report['ativacao_ns'], 750000)
        self.assertEqual(report['corte_ns'], 1250000)
        self.assertFalse(report['ensaio_fisico'] or report['serie_conferida'])
        lines = output.splitlines(keepends=True)
        for row in lines:
            for change in (b'', row * 2):
                with self.subTest(row=row), self.assertRaises(ValueError):
                    sh.capture(output.replace(row, change))
        for wrong in (output.replace(lines[3]+lines[4], lines[4]+lines[3]),
                      lines[3]+output.replace(lines[3], b''), output.replace(b'ot up ', b'ot up 0')):
            with self.assertRaises(ValueError):
                sh.capture(wrong)

    def test_signal_timing(self):
        sh = test_vm.signal_history
        refs, events, output = self.signal_fixture()
        data = dict(formato='v1', origem='qemu', **refs, eventos=events)
        def reject(item):
            with self.assertRaises(ValueError):
                sh.verify(sh.compact(item), '1234abcd')
        for i, row in enumerate(events):
            for key in ('ns', 'valor', 'amostra_ns', 'superquadro'):
                for value in (True, -1, 0 if key == 'ns' else row[key] + 1):
                    changed = events.copy()
                    changed[i] = dict(row, **{key: value})
                    with self.subTest(i=i, key=key, value=value):
                        if key == 'amostra_ns' and row[key] and value == row[key]+1:
                            with self.assertRaises(ValueError):
                                sh.verify(sh.compact(dict(data, eventos=changed)), '1234abcd', console=output)
                        else:
                            reject(dict(data, eventos=changed))
        for key, value in (('retirada_ns', events[6]['ns']), ('retirada_ns', events[7]['ns']),
                           ('inicio_ns', events[0]['ns']), ('rede_ns', events[-1]['ns']),
                           ('geracao', 12), ('origem', 'bancada'), ('epoch', 0), ('serie_sha256', 'X'*64)):
            reject(dict(data, **{key: value}))
        for bad in (events[::-1], events[:-1], events + events[-1:]):
            reject(dict(data, eventos=bad))
        with self.assertRaises(ValueError):
            sh.verify(sh.compact(data), '1234abcd', traffic=b'{}')

    def test_signal_validation_precedes_exports(self):
        sh = test_vm.signal_history
        refs, events, good = self.signal_fixture()
        dest = self.guest.parent/'signal.json'
        stats = self.guest.parent/'stats.txt'
        with patch.object(test_vm, 'check_guest', return_value=([{'crc32':'1234abcd'}], b't', b'e')), \
                patch.object(test_vm, 'queue_capture', return_value=b'{}'), \
                patch.object(test_vm, 'save_recoveries'), \
                patch.object(sh, 'references', return_value=refs), redirect_stdout(StringIO()):
            for bad in (b'', good.replace(b'epoch=130', b'epoch=131'), good.replace(b'ot down', b'ot up')):
                with self.assertRaises(ValueError):
                    test_vm.validated_exports(bad, '1234abcd', signal_record=dest, endpoints=stats)
                self.assertFalse(dest.exists() or stats.exists())
            with self.assertRaises(ValueError):
                test_vm.validated_exports(good.replace(b'ot down', b'ot up'), '1234abcd', endpoints=stats)
            self.assertFalse(stats.exists())
            test_vm.validated_exports(good, '1234abcd', signal_record=dest)
            self.assertEqual(json.loads(dest.read_bytes())['eventos'], events)
            with self.assertRaises(FileExistsError):
                test_vm.validated_exports(good, '1234abcd', signal_record=dest)

    def calibration_console(self):
        return (b'Guest checking the calibration banks after shutdown.\r\n'
                b'calmap=v1 spans=8 faults=14 writes=52 reads=312 sent=640 received=3840 senses=730\r\n'
                b'Guest verified IRQ preflight shutdown and blocked restart after unconfirmed power off.\r\n')

    def test_calibration_history(self):
        good = self.calibration_console()
        before, result, after = good.splitlines(keepends=True)
        self.verify_summary(test_vm.check_calibration, before, result, after)
        for bad in (before + good, good + after, good.replace(result, b'')):
            with self.assertRaises(RuntimeError):
                test_vm.check_calibration(bad)

    def test_calibration_precedes_exports(self):
        prior = self.descriptor_console()
        good = prior + self.calibration_console()
        target = self.guest.parent/'observed.json'
        queues = b'{"sid_omcc":64,"origem":"simulacao"}'
        with patch.object(test_vm, 'check_guest', return_value=([{'crc32':'1234abcd'}], b't', b'e')), \
                patch.object(test_vm, 'queue_capture', return_value=queues), redirect_stdout(StringIO()):
            with self.assertRaises(RuntimeError):
                test_vm.validated_exports(prior, '1234abcd', require_current=True, descriptors=target)
            for field in (b'spans', b'faults', b'writes', b'reads', b'sent', b'received', b'senses'):
                with self.assertRaises(RuntimeError):
                    test_vm.validated_exports(good.replace(field+b'=', field+b'=0'), '1234abcd', descriptors=target)
            self.assertFalse(target.exists())
            test_vm.validated_exports(good, '1234abcd', descriptors=target)
            self.assertEqual(len(json.loads(target.read_bytes())['amostras']), 168)

    def mib_console(self):
        history = test_vm.omci_history
        prior = (test_vm.HERE/'exemplo-onu.txt').read_bytes().strip()
        data = [history.WATCHDOG + prior, history.BEFORE, b'mib=v2 epoch=3 changes=8 records=32 bytes=368']
        for expected, _ in history.schedule():
            data.append(('me ' + ' '.join(map(str, expected)) + ' 15 11').encode())
        return b'\r\n'.join([*data, history.AFTER, b''])

    def test_omci_console(self):
        history = test_vm.omci_history
        good = self.mib_console()
        lines = good.splitlines(keepends=True)
        self.assertEqual(lines[3], b'me 1 10 77 2 0 0 48 0 0 10 0 2 58 41 15 11\r\n')
        self.assertEqual(lines[28], b'me 26 11 77 2 0 0 16 0 0 11 4 6 108 91 15 11\r\n')
        self.assertEqual(lines[-2], b'me 42 11 73 2 0 32768 22 0 0 0 0 10 140 123 15 11\r\n')
        raw = history.export(good, '1234abcd')
        result = history.verify(raw, '1234abcd', 3)
        self.assertEqual((result['pedidos'], result['repeticoes'], result['linhas_mib']), (42, 42, [10, 11]))
        self.assertFalse(result['ensaio_fisico'])
        self.assertNotIn(b'binding=', raw)
        for row in lines:
            for altered in (b'', row * 2):
                with self.subTest(row=row), self.assertRaises(ValueError):
                    history.export(good.replace(row, altered), '1234abcd')
        for bad in (good.replace(b'epoch=3', b'epoch=2'), good.replace(b'changes=8', b'changes=9'),
                    good.replace(b'records=32', b'records=31'), good.replace(b'bytes=368', b'bytes=367'),
                    good.replace(lines[3]+lines[4], lines[4]+lines[3]),
                    lines[4] + good.replace(lines[4], b''), good.replace(lines[5], b'extra\n'+lines[5]),
                    good.replace(b' 15 11', b' 59999999 1', 1), good.replace(b' 15 11', b' 01 1', 1),
                    good.replace(b' 15 11', b' 1 -2', 1), good.replace(b' 15 11', b' 15 11 0', 1)):
            with self.assertRaises(ValueError):
                history.export(bad, '1234abcd')

    def test_omci_fields(self):
        history = test_vm.omci_history
        good = self.mib_console()
        for line in good.splitlines(keepends=True)[3:-1]:
            for index in range(1, 15):
                parts = line.split()
                parts[index] = str(int(parts[index]) + 1).encode()
                with self.subTest(row=parts[1], index=index), self.assertRaises(ValueError):
                    history.export(good.replace(line, b' '.join(parts) + b'\r\n'), '1234abcd')

    def test_omci_csv(self):
        history = test_vm.omci_history
        raw = history.export(self.mib_console(), '1234abcd')
        for row in raw.splitlines(keepends=True):
            for replacement in (b'', row * 2):
                with self.assertRaises(ValueError):
                    history.verify(raw.replace(row, replacement), '1234abcd')
        for field in (b'QEMU', b'1234abcd', b'basico', b'estendido', b'mib_reset', b'ok',
                      b'mascara_lida', b'0000', b'140', b'123', b'repeticoes_identicas'):
            with self.subTest(field=field), self.assertRaises(ValueError):
                history.verify(raw.replace(b'"'+field+b'"', b'"invalid"', 1), '1234abcd')
        with self.assertRaises(ValueError):
            history.verify(raw, '1234abcd', 4)
        with self.assertRaises(ValueError):
            history.verify(raw, 'ffffffff')

    def test_omci_export_after_validation(self):
        good = self.mib_console()
        target = self.guest.parent/'omci.csv'
        endpoints = self.guest.parent/'statistics'
        with patch.object(test_vm, 'check_guest', return_value=([{'crc32':'1234abcd'}], b't', b'e')), \
                patch.object(test_vm, 'queue_capture', return_value=b'q'):
            with self.assertRaises(ValueError):
                test_vm.validated_exports(good.replace(b'changes=8', b'changes=7'), '1234abcd',
                                          omci=target, endpoints=endpoints)
            self.assertFalse(target.exists() or endpoints.exists())
            test_vm.validated_exports(good, '1234abcd', omci=target)
            original = target.read_bytes()
            self.assertEqual(original, test_vm.omci_history.export(good, '1234abcd'))
            with self.assertRaises(FileExistsError):
                test_vm.validated_exports(good, '1234abcd', omci=target)
            self.assertEqual(target.read_bytes(), original)

    def descriptor_console(self, rx=0, tx=9):
        lines = [
            b'omd=v1 epoch=3 gem=427 sid=64 rx=8/2048/2 checks=2 tx=16/4/1 pairs=84',
            b'ow 00000000 00000000 9ca00000 10050000 80200000 00b00040 00000000 80200000 00b00040 00000000',
        ]
        for expected, _ in test_vm.omci_history.schedule():
            size = 48 if expected[1] == 10 else 14 + 2 * (expected[2] in (0x49, 0x4e))
            for attempt in range(2):
                rx_end, tx_end = (rx == 7) << 30, (tx == 15) << 30
                values = (0x80000800 | rx_end, 0x30000000 | rx_end | size,
                          0xb8800000 | tx_end | expected[6], 0x38800000 | tx_end | expected[6])
                lines.append((f'od {rx} {tx} ' + ' '.join(f'{v:08x}' for v in values)).encode())
                rx, tx = (rx + 1) % 8, (tx + 1) % 16
        return self.mib_console() + b'\r\n'.join([*lines, test_vm.descriptor_history.AFTER, b''])

    def test_descriptor_export(self):
        history = test_vm.descriptor_history
        queues = {'sid_omcc': 64, 'origem': 'simulacao'}
        for rx, tx in ((0, 9), (7, 15), (3, 0)):
            output = self.descriptor_console(rx, tx)
            self.assertTrue(history.present(output))
            raw = history.export(output, '1234abcd', queues)
            self.assertLess(len(raw), 65536)
            record = json.loads(raw)
            self.assertEqual(record['epoch'], 3)
            summary, issues = test_vm.offline.check_descriptors(record, '1234abcd', queues=queues)
            self.assertFalse(issues)
            self.assertEqual(summary['amostras'], 168)
            for direction in ('rx', 'tx'):
                self.assertEqual(summary['por_sentido'][direction], {'basico': 40, 'estendido': 44})
            self.assertEqual([s['indice'] for s in record['amostras'][:2]], [rx, tx])
            self.assertEqual([s['bytes_omci'] for s in record['amostras'][-4:]], [16, 22, 16, 22])
            self.assertNotIn(b'cookie', raw)
            self.assertNotIn(b'addr', raw)

    def test_descriptor_layout_and_order(self):
        history = test_vm.descriptor_history
        queues = {'sid_omcc': 64, 'origem': 'simulacao'}
        good = self.descriptor_console()
        lines = good.splitlines(keepends=True)[-87:]
        for key in (b'epoch=3', b'gem=427', b'sid=64', b'rx=8/2048/2', b'checks=2', b'tx=16/4/1', b'pairs=84'):
            with self.subTest(key=key), self.assertRaises(ValueError):
                history.export(good.replace(lines[0], lines[0].replace(key, key+b'0')), '1234abcd', queues)
        for row in lines:
            for replacement in (b'', row * 2):
                with self.assertRaises(ValueError):
                    history.export(good.replace(row, replacement, 1), '1234abcd', queues)
        for bad in (good.replace(lines[2]+lines[3], lines[3]+lines[2], 1),
                    good.replace(b'od 0 9 ', b'od 0 09 ', 1), good.replace(b'od 0 9 ', b'od 0 8 ', 1),
                    good.replace(b'od 0 9 ', b'od 1 9 ', 1), good.replace(lines[2], b'gap\n'+lines[2], 1),
                    lines[1] + good.replace(lines[1], b''), good.replace(b'10050000', b'10050001')):
            with self.assertRaises(ValueError):
                history.export(bad, '1234abcd', queues)
        for key, value in (('sid_omcc', 63), ('origem', 'bancada')):
            with self.assertRaises(ValueError):
                history.export(good, '1234abcd', {**queues, key: value})

    def test_descriptor_words(self):
        history = test_vm.descriptor_history
        good = self.descriptor_console()
        queues = {'sid_omcc': 64, 'origem': 'simulacao'}
        lines = good.splitlines(keepends=True)
        for index in range(len(lines)-86, len(lines)-1):
            line = lines[index]
            for field in range(1 if line.startswith(b'ow ') else 3, len(line.split())):
                words = line.split()
                words[field] = f'{int(words[field], 16) ^ 1:08x}'.encode()
                altered = lines.copy()
                altered[index] = b' '.join(words) + b'\r\n'
                with self.subTest(index=index, field=field), self.assertRaises(ValueError):
                    history.export(b''.join(altered), '1234abcd', queues)

    def test_descriptor_validation_precedes_writes(self):
        good = self.descriptor_console()
        prior = self.mib_console()
        self.assertFalse(test_vm.descriptor_history.present(prior))
        json_path = self.guest.parent/'descriptors.json'
        csv_path = self.guest.parent/'exchanges.csv'
        queues = b'{"sid_omcc":64,"origem":"simulacao"}'
        with patch.object(test_vm, 'check_guest', return_value=([{'crc32':'1234abcd'}], b't', b'e')), \
                patch.object(test_vm, 'queue_capture', return_value=queues), redirect_stdout(StringIO()):
            for output, kwargs in ((prior, dict(descriptors=json_path)),
                                   (prior + self.calibration_console() + self.irq_console(), dict(require_current=True)),
                                   (good.replace(b'checks=2', b'checks=1'), {})):
                with self.assertRaises(ValueError):
                    test_vm.validated_exports(output, '1234abcd', omci=csv_path, **kwargs)
                self.assertFalse(csv_path.exists() or json_path.exists())
            test_vm.validated_exports(good, '1234abcd', descriptors=json_path, omci=csv_path)
            self.assertEqual(len(json.loads(json_path.read_bytes())['amostras']), 168)
            self.assertEqual(csv_path.read_bytes(), test_vm.omci_history.export(prior, '1234abcd'))
            with self.assertRaises(FileExistsError):
                test_vm.validated_exports(good, '1234abcd', descriptors=json_path)

    def irq_console(self):
        return (b'Guest checking GMAC IRQ ownership across reopen.\r\n'
                b'irqowner=v1 requests=2 foreign=1 stale=11 first=1 next=3\r\n'
                b'Guest verified GMAC RX preparation and service status through shutdown.\r\n')

    def test_irq_owner_history(self):
        good = self.irq_console()
        before, result, after = good.splitlines(keepends=True)
        self.verify_summary(test_vm.check_irq_owner, before, result, after)
        for bad in (good+after, before+good, good.replace(result, b'')):
            with self.assertRaises(RuntimeError):
                test_vm.check_irq_owner(bad)

    def clean_console(self, old=False):
        return (b'Guest checking inactive RX2 memory.\r\n'
                + (b'rxclean=v1 bind=10 attach=10 release=10\r\n' if old else
                   b'rxclean=v2 bind=10 attach=10 release=10 cold=8 replaced=18 reused=2 stale=15\r\n'))

    def sid_console(self):
        return (b'Guest checking management SID isolation.\r\n'
                b'sidgate=v2 refused=11 conflicts=1 opens=30 closed=30 shared=188 inactive=15 dropped=1\r\n')

    def feedback_console(self):
        return (b'Guest checking independent RX2 feedback.\r\n'
                b'rxfeedback=v1 refused=8 retained=20 status=8021 format=7150 open=2754 busy=12\r\n')

    def tx_console(self):
        return (b'Guest checking independent OMCC TX feedback.\r\n'
                b'txfeedback=v1 refused=6 stale=10 aliases=2 retained=12 live=4 samples=5555 active=2755 busy=13\r\n')

    def test_sid_gate_history(self):
        before, result = self.sid_console().splitlines(keepends=True)
        after = self.clean_console().splitlines(keepends=True)[0]
        self.verify_summary(test_vm.check_sid_gate, before, result, after)
        tail = self.clean_console() + self.irq_console() + self.output
        for version, block in ((test_vm.ALLOC_FORMAT, before + result),
                               (test_vm.SID_FORMAT, b''), (test_vm.SID_FORMAT, before),
                               (test_vm.SID_FORMAT, before + before + result),
                               (test_vm.SID_FORMAT, result + before + result)):
            self.host.write_bytes(version + b'\n' + self.header)
            self.guest.write_bytes(block + tail)
            with patch.object(test_vm, 'validated_exports') as publish:
                with self.assertRaises(RuntimeError):
                    test_vm.replay_guest(self.host, self.guest)
                publish.assert_not_called()

    def test_rx_clean_history(self):
        before, result = self.clean_console().splitlines(keepends=True)
        after = self.irq_console().splitlines(keepends=True)[0]
        self.verify_summary(test_vm.check_rx_clean, before, self.clean_console(True).splitlines(keepends=True)[1], after)
        self.host.write_bytes(test_vm.ALLOC_FORMAT + b'\n' + self.header)
        for block in (b'', before+before+result, result, result+before, before+result+after,
                      before+result.replace(b'bind=10', b'bind=9')):
            self.guest.write_bytes(block + self.irq_console() + self.output)
            with patch.object(test_vm, 'validated_exports') as publish:
                with self.assertRaises(RuntimeError):
                    test_vm.replay_guest(self.host, self.guest)
                publish.assert_not_called()

    def test_rx_allocation_version(self):
        current = self.clean_console()
        before, result = current.splitlines(keepends=True)
        old = self.clean_console(True)
        for version, good, wrong in ((test_vm.ALLOC_FORMAT, current, old),
                                     (test_vm.CLEAN_FORMAT, old, current),
                                     (test_vm.IRQ_FORMAT, b'', current)):
            self.host.write_bytes(version + b'\n' + self.header)
            with patch.object(test_vm, 'validated_exports') as publish, redirect_stdout(StringIO()):
                self.guest.write_bytes(good + self.irq_console() + self.output)
                test_vm.replay_guest(self.host, self.guest)
                publish.assert_called_once()
                publish.reset_mock()
                bad = [wrong, current + old, current * 2, before, result]
                if good == current:
                    bad += [b'', current.replace(b'v2', b'v1'), current.replace(b'v2', b'v3')]
                    bad.extend(current.replace(field, field+b'0') for field in result.split()[1:])
                for block in bad:
                    self.guest.write_bytes(block + self.irq_console() + self.output)
                    with self.subTest(version=version, block=block), self.assertRaises(RuntimeError):
                        test_vm.replay_guest(self.host, self.guest)
                    publish.assert_not_called()

    def test_capture_requires_evidence(self):
        header = test_vm.IRQ_FORMAT + b'\n'
        for invalid in (header*2, header.replace(b'v5', b'v4'), header + b'other\n'):
            self.host.write_bytes(invalid + self.header)
            with self.assertRaisesRegex(RuntimeError, 'Host log'):
                test_vm.replay_guest(self.host, self.guest)
        self.host.write_bytes(header + self.header)
        target = self.guest.parent/'test.txt'
        with patch.object(test_vm, 'check_guest', return_value=([{'crc32':'1234abcd'}], b't', b'e')), \
                redirect_stdout(StringIO()):
            for bad in (b'', self.irq_console().replace(b'foreign=1', b'foreign=2'),
                        self.irq_console().replace(b'first=1', b'first=3')):
                self.guest.write_bytes(self.calibration_console() + bad + self.output)
                with self.assertRaisesRegex(RuntimeError, 'IRQ ownership'):
                    test_vm.replay_guest(self.host, self.guest, endpoints=target)
                self.assertFalse(target.exists())

    def test_rx_ops_history(self):
        before = b'Guest verified GMAC RX preparation and service status through shutdown.\r\n'
        result = (b'omcctx=v1 refused=12 aborted=6 live=4 retained=2 opens=29 closed=29\r\n'
                  b'rxops=v1 invalid=20 foreign=16 released=8 blocked=36 attached=4 retired=3 preserved=4 unsafe=28\r\n')
        after = b'Guest verified GMAC TX stop and wake, failed doorbell, late reclaim and conduit shutdown.\r\n'
        self.verify_summary(test_vm.check_rx_ops, before, result, after)

    def profile_fixture(self):
        profile = queue_profile.load(queue_profile.GUEST)
        record = queue_profile.load(test_vm.HERE/'exemplo-filas.json')
        binding = test_vm.offline.parse_binding((test_vm.HERE/'exemplo-onu.txt').read_bytes())
        return profile, record, record['crc32'], binding

    def test_queue_profile(self):
        p, record, crc, binding = self.profile_fixture()
        summary = queue_profile.check(p, record, crc, binding)
        self.assertFalse(summary['ensaio_fisico'])
        self.assertEqual((summary['rota_ativa'], summary['geracao']), (2, 9))
        self.assertEqual([s['fila_fisica_us'] for s in summary['seletores']], [75, 75, 93])
        rows = p['rotas']
        for bad in (dict(p, rotas=rows[:2]), dict(p, rotas=rows[::-1]), dict(p, rotas=rows*2),
                    dict(p, sid_omcc=65), dict(p, slot_omcc=False), dict(p, origem='bancada'),
                    dict(p, crc32='00000000'), dict(p, formato='v2'), dict(p, extra=0)):
            with self.assertRaises(ValueError):
                queue_profile.check(bad, record, crc, binding)
        with self.assertRaises(ValueError):
            queue_profile.check(p, dict(record, leituras=record['leituras'][:-1]), crc, binding)
        with self.assertRaises(ValueError):
            queue_profile.check(p, record, crc, (dict(binding[0], generation=10), binding[1]))
        with TemporaryDirectory() as tmp:
            path = Path(tmp)/'profile'
            path.write_text('{"formato":"v1","formato":"v1"}')
            with self.assertRaises(ValueError):
                queue_profile.load(path)

    def test_queue_profile_unused(self):
        p, record, crc, binding = self.profile_fixture()
        row = p['rotas'][2]
        for key, val in row.items():
            damaged = row.copy()
            del damaged[key]
            altered = [damaged, dict(row, **{key: None})]
            if key in queue_profile.SELECTORS:
                for n in (True, -1, queue_profile.SELECTORS[key]+1, float(val)):
                    altered.append(dict(row, **{key: n}))
            else:
                altered.append(dict(row, **{key: [] if key == 'vlans' else int(val) ^ 1}))
            for bad in altered:
                with self.subTest(field=key), self.assertRaises(ValueError):
                    queue_profile.check(dict(p, rotas=[*p['rotas'][:2], bad]), record, crc, binding)

    def test_queue_profile_conflicts(self):
        for name, value in [('repouso_us', 1), ('repouso_ds', 0)]:
            p, record, crc, binding = self.profile_fixture()
            p['rotas'][0][name] = value
            with self.assertRaisesRegex(ValueError, 'Repouso'):
                queue_profile.check(p, record, crc, binding)
        for slot, local, refusal in [(16, 11, 'dois T-CONT'), (24, 31, 'especial'), (24, 11, None)]:
            p, record, crc, binding = self.profile_fixture()
            record['rotas'][2]['slot'] = slot
            p['rotas'][2].update(slot=slot, local_us=local)
            if refusal:
                with self.assertRaisesRegex(ValueError, refusal):
                    queue_profile.check(p, record, crc, binding)
            else:
                result = queue_profile.check(p, record, crc, binding)
                self.assertEqual(result['seletores'][2]['fila_fisica_us'], 107)

    def test_queue_owner_history(self):
        before = b'Guest verified GMAC TX stop and wake, failed doorbell, late reclaim and conduit shutdown.\r\n'
        result = b'queueowner=v1 invalid=24 stale=7 busy=1 aborted=1 claims=4 drops=4 gem=3\r\n'
        after = b'Guest verified exclusive scheduler ownership across three service recoveries.\r\n'
        self.verify_summary(test_vm.check_queue_owner, before, result, after)

    def data_console(self):
        return (b'Guest verified GMAC TX stop and wake, failed doorbell, late reclaim and conduit shutdown.\r\n'
                b'queueowner=v1 invalid=24 stale=7 busy=1 aborted=1 claims=4 drops=4 gem=3\r\n'
                b'datafeedback=v2 profiles=8 queues=48 gem=48 cycles=3 stopped=45 idle=3 live=12 lost=36\r\n'
                b'Guest verified exclusive scheduler ownership across three service recoveries.\r\n')

    def test_data_feedback_history(self):
        def check(raw):
            test_vm.check_data_feedback(raw, test_vm.DATA_FORMAT)
            test_vm.check_queue_owner(raw)

        before, owner, sample, after = self.data_console().splitlines(keepends=True)
        self.verify_summary(check, before+owner, sample, after)
        prefix = (self.tx_console()+self.feedback_console()+self.sid_console()+
                  self.clean_console()+self.irq_console())
        for version, data in ((test_vm.CAPTURE_FORMAT, b''), (test_vm.DIGEST_FORMAT, sample),
                              (test_vm.EARLY_DATA_FORMAT, sample),
                              (test_vm.CAPTURE_FORMAT, test_vm.scheduler_history.EARLY_FEEDBACK+b'\n'),
                              (test_vm.CAPTURE_FORMAT, sample+sample),
                              (test_vm.CAPTURE_FORMAT, sample.replace(b'queues=48', b'queues=47'))):
            console = prefix + before + owner + data + after + self.output
            self.host.write_bytes(version + b'\n' + self.header + test_vm.console_stamp(console))
            self.guest.write_bytes(console)
            with patch.object(test_vm, 'validated_exports') as publish:
                with self.assertRaisesRegex(RuntimeError, 'Data engine feedback'):
                    test_vm.replay_guest(self.host, self.guest)
                publish.assert_not_called()
        old = prefix + before + owner + after + self.output
        self.host.write_bytes(test_vm.DIGEST_FORMAT + b'\n' + self.header + test_vm.console_stamp(old))
        self.guest.write_bytes(old)
        with redirect_stdout(StringIO()), patch.object(test_vm, 'validated_exports') as publish:
            test_vm.replay_guest(self.host, self.guest)
            publish.assert_called_once()

    def drain_console(self):
        result = b'queuedrain=v1 refused=5 cycles=3 busy=6 idle=7 waits=10 rebound=1\r\n'
        end = test_vm.scheduler_history.OWNER_END
        return self.data_console().replace(end, result + end)

    def test_queue_drain_history(self):
        def check(raw):
            test_vm.check_data_feedback(raw, test_vm.CAPTURE_FORMAT)
            test_vm.check_queue_owner(raw)

        before, owner, sample, drain, after = self.drain_console().splitlines(keepends=True)
        self.verify_summary(check, before+owner+sample, drain, after)
        prefix = (self.tx_console()+self.feedback_console()+self.sid_console()+
                  self.clean_console()+self.irq_console())
        for version, data in ((test_vm.CAPTURE_FORMAT, b''), (test_vm.DATA_FORMAT, drain),
                              (test_vm.CAPTURE_FORMAT, drain+drain),
                              (test_vm.CAPTURE_FORMAT, drain.replace(b'waits=10', b'waits=9'))):
            console = prefix + before + owner + sample + data + after + self.output
            self.host.write_bytes(version + b'\n' + self.header + test_vm.console_stamp(console))
            self.guest.write_bytes(console)
            with patch.object(test_vm, 'validated_exports') as publish:
                with self.assertRaisesRegex(RuntimeError, 'Queue drain'):
                    test_vm.replay_guest(self.host, self.guest)
                publish.assert_not_called()

    def test_status_bus_history(self):
        before = b'Guest verified IRQ preflight shutdown and blocked restart after unconfirmed power off.\r\n'
        result = b'statusbus=v1 refused=11 conflicts=2 released=3 bound=2 preflight=5 retained=2\r\n'
        after = b'rxstorage=v1 bind=4 unbind=10\r\n'
        self.verify_summary(test_vm.check_status_bus, before, result, after)

    def test_board_history(self):
        before, result = test_vm.BOARD_BEGIN + b'\r\n', test_vm.BOARD_RESULT + b'\r\n'
        after = b'statusbus=v1 refused=11 conflicts=2 released=3 bound=2 preflight=5 retained=2\r\n'
        self.verify_summary(test_vm.check_board, before, result, after)
        # The status record must follow the board when a console has both.
        tail = b'rxstorage=v1 bind=4 unbind=10\r\n'
        test_vm.check_status_bus(before + result + after + tail)
        for output in (before + after + result + tail, result + before + after + tail,
                       before + result.replace(b'halts=3', b'halts=2') + after + tail):
            with self.assertRaises(RuntimeError):
                test_vm.check_status_bus(output)

    def test_queue_map_history(self):
        good = (b'scheduler=v1 generation=7 installed=5 restored=4\n'
                b'scheduler=v1 generation=11 installed=8 restored=8\n'
                b'scheduler=v1 generation=12 installed=9 restored=9\n'
                b'scheduler=v1 generation=254 installed=97 restored=250\n'
                b'qmap=v1 refused=18 aborted=4 writes=1218 opened=101 closed=101 restored=254')
        def console(record):
            windows = [
                (b'Guest verified bounded reservation retries, ...', b'Controller events verified.'),
                (b'Guest verified eight TO1 boundaries ...', b'Guest entered O5 after three withheld ...'),
                (b'Recovery signal durante guard ...', b'Recovery signal depois guard ...'),
                (b'Guest verified O5 recovery after LOS, ...', b'Guest verified conflicting encryption, ...'),
                (b'gpio=v2 ...', b'rxgate=v1 ...'),
            ]
            rows = record.splitlines()
            lines = [row for i, pair in enumerate(windows)
                     for row in [pair[0], *rows[i:i+1], pair[1]]]
            return b'\r\n'.join(lines + rows[len(windows):]) + b'\r\n'

        with redirect_stdout(StringIO()):
            test_vm.check_queue_map(console(good))
        history = test_vm.scheduler_history
        checkpoint = self.sid_console() + self.clean_console() + self.irq_console() + history.TX_RESULT + b'\r\n'
        block = console(good).replace(b'gpio=v2', checkpoint + b'gpio=v2')
        exported = history.export(block, '1234abcd')
        self.assertTrue(exported.startswith(b'queues=v2 source=qemu crc32=1234abcd\n'))
        self.assertEqual(history.read_export(exported, '1234abcd', sid_gate=True)[2:],
                         ((11, 1, 30, 30, 188, 15, 1), (12, 6, 4, 2, 29, 29)))
        observed = block.replace(b'gpio=v2', self.data_console() + b'gpio=v2')
        current = history.export(observed, '1234abcd')
        self.assertEqual(current, exported.replace(b'queues=v2', b'queues=v3') +
                         history.OWNER_RESULT + b'\n' + history.DATA_FEEDBACK + b'\n')
        self.assertEqual(history.read_export(current, '1234abcd', data=True),
                         (*history.read_export(exported, '1234abcd', sid_gate=True),
                          (24, 7, 1, 1, 4, 4, 3), (8, 48, 48, 3, 45, 3, 12, 36)))
        full = block.replace(b'gpio=v2', self.drain_console() + b'gpio=v2')
        latest = history.export(full, '1234abcd')
        self.assertEqual(latest, current.replace(b'queues=v3', b'queues=v4') + history.DRAIN_RESULT + b'\n')
        self.assertEqual(history.read_export(latest, '1234abcd', drain=True),
                         (*history.read_export(current, '1234abcd', data=True), (5, 3, 6, 7, 10, 1)))
        with self.assertRaises(ValueError):
            history.read_export(latest, '1234abcd', data=True)
        for bad in (current, latest.replace(b'rebound=1', b'rebound=0'),
                    latest.replace(history.DRAIN_RESULT, b''), latest + history.DRAIN_RESULT + b'\n'):
            with self.assertRaises(ValueError):
                history.read_export(bad, '1234abcd', drain=True)
        for bad in (full.replace(history.DATA_FEEDBACK, history.EARLY_FEEDBACK),
                    full.replace(history.DATA_FEEDBACK, b''), full.replace(b'waits=10', b'waits=11'),
                    full.replace(b'queuedrain=', b'other\r\nqueuedrain='),
                    observed + history.DRAIN_RESULT + b'\r\n', full + history.DRAIN_RESULT + b'\r\n'):
            with self.assertRaises(ValueError):
                history.export(bad, '1234abcd')
        prior = observed.replace(history.DATA_FEEDBACK, history.EARLY_FEEDBACK)
        self.assertEqual(history.export(prior, '1234abcd'), exported)
        test_vm.check_data_feedback(prior, test_vm.EARLY_DATA_FORMAT)
        with redirect_stdout(StringIO()):
            test_vm.check_queue_owner(prior)
        with self.assertRaises(ValueError):
            history.read_export(current, '1234abcd', sid_gate=True)
        for bad in (exported, current.replace(b'queues=48', b'queues=47'), current.replace(b'cycles=3', b'cycles=4'),
                    current.replace(history.OWNER_RESULT, b''), current.replace(b'drops=4', b'drops=3'),
                    current.replace(b'stopped=45', b'stopped=44'), current.replace(b'live=12', b'live=11'),
                    current.replace(history.DATA_FEEDBACK, history.EARLY_FEEDBACK)):
            with self.assertRaises(ValueError):
                history.read_export(bad, '1234abcd', data=True)
        for bad in (self.data_console() + block, block + self.data_console(), observed + self.data_console(),
                    observed.replace(history.OWNER_RESULT, b''), observed.replace(history.OWNER_END, b''),
                    observed.replace(b'datafeedback=', b'other\ndatafeedback='), observed.replace(history.SID_BEGIN, b'')):
            with self.assertRaises(ValueError):
                history.export(bad, '1234abcd')
        with self.assertRaises(ValueError):
            history.read_export(exported, '1234abcd')
        for bad in (console(good) + checkpoint, checkpoint + console(good), block + checkpoint,
                    block.replace(history.TX_RESULT, b''), block.replace(history.SID_END, b''),
                    block.replace(b'opens=29', b'opens=30'), block.replace(b'shared=188', b'shared=190'),
                    block.replace(b'inactive=15', b'inactive=14'), block.replace(b'dropped=1', b'dropped=0')):
            with self.assertRaises(ValueError):
                history.export(bad, '1234abcd')
        for bad in (good, console(good).replace(b'Recovery signal durante', b'Recovery signal antes'),
                    console(good).replace(b'gpio=', b'gpio=extra\r\ngpio=')):
            with self.assertRaisesRegex(RuntimeError, 'service phase'):
                test_vm.check_queue_map(bad)
        export = self.host.with_name('scheduler.txt')
        self.guest.write_bytes(console(good) + self.output)
        with patch.object(test_vm, 'check_guest', return_value=([{'crc32': '1234abcd'}], b'traffic', b'endpoints')), \
                patch.object(test_vm, 'queue_capture', side_effect=ValueError) as capture:
            with self.assertRaises(ValueError):
                test_vm.replay_guest(self.host, self.guest, scheduler=export)
            self.assertFalse(export.exists())
            capture.side_effect = None
            capture.return_value = b'queues'
            test_vm.replay_guest(self.host, self.guest, scheduler=export)
            self.assertEqual(export.read_bytes(), b'queues=v1 source=qemu crc32=1234abcd\n' + good + b'\n')
            with self.assertRaises(FileExistsError):
                test_vm.replay_guest(self.host, self.guest, scheduler=export)
        for bad in (b'', good + b'\n' + good, good + b' extra=1',
                    good.replace(b'refused=18', b'refused=17'),
                    good.replace(b'aborted=4', b'aborted=3'),
                    good.replace(b'opened=101', b'opened=100'),
                    good.replace(b'closed=101', b'closed=102'),
                    good.replace(b'writes=1218', b'writes=1217'),
                    good.replace(b'restored=254', b'restored=253'),
                    good.replace(b'1218', b'1216').replace(b'101', b'100'),
                    good.replace(b'1218', b'01218'), good.split(b'\n', 1)[1],
                    good.replace(b'installed=5 ', b'installed=4 '),
                    good.replace(b'generation=11', b'generation=12'),
                    good.replace(b'restored=250', b'restored=251')):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                test_vm.check_queue_map(console(bad))

    def test_gmac_registration_export(self):
        gm = test_vm.gmac_history
        old = (test_vm.HERE.parent/'GMAC-OMCC-21d1b9a1.txt').read_bytes()
        rows = old.splitlines(keepends=True)
        start = self.irq_console()
        output = (start + b''.join(rows[1:5]) + b'gpio=v2 ...\nqmap=v1 ...\n' +
                  b''.join(rows[5:]) + self.output)
        new = gm.export(output, '21d1b9a1')
        header, item, other = new.split(b'\n', 2)
        self.assertEqual(header, b'gmac=v5 source=qemu crc32=21d1b9a1')
        self.assertEqual(other, old.partition(b'\n')[2])
        self.assertEqual(item, start.splitlines()[1])
        values = gm.read_export(new, '21d1b9a1', registration=True)
        self.assertEqual(gm.check_summary(output), values)
        self.assertEqual(values[-1], (2, 1, 11, 1, 3))
        self.assertEqual(values[:-1], gm.read_export(old, '21d1b9a1', integrated=True))
        with self.assertRaises(ValueError):
            gm.read_export(new, '21d1b9a1', integrated=True)
        for raw in (old, new.replace(item, b''), new.replace(item, item+b'\n'+item),
                    new.replace(item, item+b' extra=0'), new.replace(b'next=3', b'next=1'),
                    new.replace(b'stale=11', b'stale=10')):
            with self.assertRaises(ValueError):
                gm.read_export(raw, '21d1b9a1', registration=True)
        for malformed in (output.replace(item, b''), start+output, output[len(start):]+start):
            with self.assertRaises(ValueError):
                gm.export(malformed, '21d1b9a1')

    def test_gmac_feedback_export(self):
        gm = test_vm.gmac_history
        crc = '21d1b9a1'
        old = (test_vm.HERE.parent/'GMAC-IRQ-21d1b9a1.txt').read_bytes()
        rows = old.splitlines(keepends=True)
        block = self.feedback_console()
        rest = self.sid_console() + self.clean_console() + self.irq_console()
        output = (block + rest + b''.join(rows[2:6]) + b'gpio=v2 ...\nqmap=v1 ...\n' +
                  b''.join(rows[6:]) + self.output)
        new = gm.export(output, crc)
        self.assertEqual(new.split(b'\n', 2), [b'gmac=v6 source=qemu crc32=21d1b9a1',
                                               block.splitlines()[1], old.partition(b'\n')[2]])
        values = gm.read_export(new, crc, feedback=True)
        self.assertEqual(gm.check_summary(output), values)
        self.assertEqual(values[-1], (8, 20, 8021, 7150, 2754, 12))
        self.assertEqual(values[:-1], gm.read_export(old, crc, registration=True))
        with self.assertRaises(ValueError):
            gm.read_export(new, crc, registration=True)
        for bad in (old, new.replace(b'retained=20', b'retained=19'), new.replace(b'open=2754', b'open=33'),
                    new.replace(b'busy=12', b'busy=5'), new.replace(b'format=7150', b'format=4393'),
                    new.replace(b'status=8021', b'status=4427'), new.replace(b'busy=12', b'busy=8021'),
                    new.replace(b'open=2754', b'open=4294967296'), new.replace(b'status=8021', b'status=08021')):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                gm.read_export(bad, crc, feedback=True)
        for bad in (block + output, block + b'other\n' + output[len(block):],
                    output.replace(gm.FEEDBACK_END, b''), output.replace(self.irq_console(), b'')):
            with self.assertRaises(ValueError):
                gm.export(bad, crc)
        for version, prefix in ((test_vm.RX_FORMAT, b''), (test_vm.SID_FORMAT, block),
                                (test_vm.RX_FORMAT, block.splitlines(keepends=True)[0])):
            self.host.write_bytes(version + b'\n' + self.header)
            self.guest.write_bytes(prefix + rest + self.output)
            with patch.object(test_vm, 'validated_exports') as publish:
                with self.assertRaisesRegex(RuntimeError, 'RX2 feedback'):
                    test_vm.replay_guest(self.host, self.guest)
                publish.assert_not_called()

    def test_gmac_tx_feedback_export(self):
        gm = test_vm.gmac_history
        crc = '21d1b9a1'
        old = (test_vm.HERE.parent/'GMAC-RETORNO-21d1b9a1.txt').read_bytes()
        rows = old.splitlines(keepends=True)
        block = self.tx_console()
        rest = gm.FEEDBACK_BEGIN+b'\n'+rows[1]+self.sid_console()+self.clean_console()+self.irq_console()
        output = (block + rest + gm.TX_RESULT + b'\n' + b''.join(rows[3:7]) +
                  b'gpio=v2 ...\nqmap=v1 ...\n' + b''.join(rows[7:]) + self.output)
        new = gm.export(output, crc)
        self.assertEqual(new.split(b'\n', 3), [b'gmac=v7 source=qemu crc32=21d1b9a1',
                                               block.splitlines()[1], gm.TX_RESULT, old.partition(b'\n')[2]])
        values = gm.read_export(new, crc, tx=True)
        self.assertEqual(gm.check_summary(output), values)
        self.assertEqual(values[-1], (6, 10, 2, 12, 4, 5555, 2755, 13, 29, 29))
        self.assertEqual(values[:-1], gm.read_export(old, crc, feedback=True))
        full = output.replace(self.output, self.stop_console())
        latest = gm.export(full, crc)
        self.assertEqual(latest, new.replace(b'gmac=v7', b'gmac=v8') + gm.IRQ_STOP + b'\n')
        self.assertEqual(gm.read_export(latest, crc, stop=True), (*values, (3, 8, 3, 2, 1, 6)))
        self.assertEqual(gm.check_summary(full), gm.read_export(latest, crc, stop=True))
        with self.assertRaises(ValueError):
            gm.read_export(latest, crc, tx=True)
        for bad in (new, latest.replace(gm.IRQ_STOP, b''), latest + gm.IRQ_STOP + b'\n',
                    latest.replace(b'stops=2', b'stops=1'), latest.replace(gm.IRQ_OWNER, b'')):
            with self.assertRaises(ValueError):
                gm.read_export(bad, crc, stop=True)
        for bad in (full.replace(b'last=6', b'last=4'), full.replace(gm.IRQ_STOP, b'other\n'+gm.IRQ_STOP),
                    output + gm.IRQ_STOP + b'\n', full + gm.IRQ_STOP + b'\n',
                    full.replace(gm.IRQ_STOP, gm.IRQ_STOP+b'\nextra')):
            with self.assertRaises(ValueError):
                gm.export(bad, crc)
        with self.assertRaises(ValueError):
            gm.read_export(new, crc, feedback=True)
        for bad in (old, new.replace(b'aliases=2', b'aliases=1'), new.replace(b'closed=29', b'closed=28'),
                    new.replace(b'samples=5555', b'samples=4468'), new.replace(b'active=2755', b'active=28'),
                    new.replace(b'busy=13', b'busy=5555'), new.replace(b'active=2755', b'active=4294967296'),
                    new.replace(b'busy=13', b'busy=013'), new.replace(gm.TX_RESULT, b'')):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                gm.read_export(bad, crc, tx=True)
        for bad in (block + output, block + b'other\n' + output[len(block):],
                    output.replace(gm.TX_RESULT, b''), output+gm.TX_RESULT+b'\n',
                    output.replace(gm.TX_RESULT+b'\n', b'') + gm.TX_RESULT+b'\n'):
            with self.assertRaises(ValueError):
                gm.export(bad, crc)
        for version, prefix in ((test_vm.TX_FORMAT, b''), (test_vm.RX_FORMAT, block),
                                (test_vm.TX_FORMAT, block.splitlines(keepends=True)[0])):
            self.host.write_bytes(version + b'\n' + self.header)
            self.guest.write_bytes(prefix + rest + self.output)
            with patch.object(test_vm, 'validated_exports') as publish:
                with self.assertRaisesRegex(RuntimeError, 'OMCC TX feedback'):
                    test_vm.replay_guest(self.host, self.guest)
                publish.assert_not_called()

    def test_gmac_export_after_validation(self):
        counters = (b'rxgate=v1 refused=5 stopped=6 opens=18 injected=9 closes=27\n'
                    b'rxirq=v1 refused=2 enabled=80 disabled=80 samples=201 ack=100 shared=30 lan=40\n'
                    b'rxfence=v1 retained=6 confirmed=118\n'
                    b'rxring=v2 probes=26 retained=26 cursor=2 writes=120 bases=90 samples=201\n')
        owner = b'rxowner=v1 refused=20 retained=14 preopen=5 conflicts=2 rebound=1\n'
        storage = b'rxstorage=v1 bind=4 unbind=10\r\n'
        ops = b'rxops=v1 invalid=20 foreign=16 released=8 blocked=36 attached=4 retired=3 preserved=4 unsafe=28\n'
        bus = b'statusbus=v1 refused=11 conflicts=2 released=3 bound=2 preflight=5 retained=2\n'
        prefix = ops + b'Other guest data\r\n' + bus + storage + owner + b'gpio=v2 ...\r\nqmap=v1 ...\r\n'
        output = prefix + counters.replace(b'\n', b'\r\n') + self.output
        self.guest.write_bytes(output)
        export = self.host.with_name('gmac.txt')
        trials = [{'crc32': '1234abcd'}]
        with patch.object(test_vm, 'check_guest', return_value=(trials, b'traffic', b'endpoints')), \
                patch.object(test_vm, 'queue_capture', side_effect=ValueError) as capture:
            with self.assertRaises(ValueError):
                test_vm.replay_guest(self.host, self.guest, gmac=export)
            self.assertFalse(export.exists())
            capture.side_effect = None
            capture.return_value = b'queues'
            test_vm.replay_guest(self.host, self.guest, gmac=export)
            self.assertEqual(export.read_bytes(), b'gmac=v4 source=qemu crc32=1234abcd\n'
                             + ops + bus + storage.replace(b'\r', b'') + owner + counters)
            self.assertEqual(test_vm.gmac_history.check_summary(output),
                             test_vm.gmac_history.read_export(export.read_bytes(), '1234abcd', integrated=True))
            with self.assertRaises(ValueError):
                test_vm.gmac_history.read_export(export.read_bytes(), '1234abcd', owner=True)
            with self.assertRaises(ValueError):
                test_vm.gmac_history.read_export(export.read_bytes(), '1234abcd', gate=True)
            with self.assertRaises(FileExistsError):
                test_vm.replay_guest(self.host, self.guest, gmac=export)
        rows = tuple(counters.splitlines(keepends=True))
        malformed = [prefix + b''.join(order) + self.output for order in permutations(rows) if order != rows]
        for row in rows:
            for replacement in (b'', row * 2, row + b'extra\n'):
                malformed.append(prefix + counters.replace(row, replacement) + self.output)
        malformed.extend((output.replace(owner, b''), owner + output, output.replace(owner, owner + b'extra\n'),
                          output.replace(b'gpio=', b'other='), output.replace(b'qmap=', b'other=')))
        for row in (ops, bus):
            for replacement in (b'', row * 2, row.replace(b'v1', b'v2')):
                malformed.append(output.replace(row, replacement))
        malformed.extend((output.replace(bus, bus + b'extra\n'),
                          output.replace(ops, b'') + ops,
                          output.replace(b'shared=30', b'shared=2'),
                          output.replace(b'shared=30 lan=40', b'shared=3 lan=3'),
                          output.replace(b'opens=18 injected=9 closes=27', b'opens=3 injected=9 closes=12')))
        for replacement in (b'', storage * 2, storage + b'extra\n',
                            storage.replace(b'bind=4', b'bind=3'),
                            storage.replace(b'unbind=10', b'unbind=9'),
                            storage + storage.replace(b'bind=4', b'bind=04')):
            malformed.append(output.replace(storage, replacement))
        malformed.extend((output + counters, output.replace(b'118', b'117'),
                          output.replace(b'201', b'201 extra'), output + b'UF_ONU_VM_OK\n',
                          b'UF_ONU_VM_FAILED\n' + output,
                          output.replace(b'opens=18 injected=9 closes=27', b'opens=91 injected=9 closes=100')))
        for bad in malformed:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                test_vm.gmac_history.check_summary(bad)
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                test_vm.gmac_history.export(bad, '1234abcd')

    def test_rx_owner_history(self):
        good = b'rxowner=v1 refused=20 retained=14 preopen=5 conflicts=2 rebound=1'
        self.assertEqual(test_vm.gmac_history.check_rx_owner_history(good), (20, 14, 5, 2, 1))
        for bad in (b'', good + b'\n' + good, good + b' extra=1', good.replace(b'20', b'19'),
                    good.replace(b'14', b'13'), good.replace(b'preopen=5', b'preopen=4'),
                    good.replace(b'conflicts=2', b'conflicts=1'),
                    good.replace(b'rebound=1', b'rebound=2'), good.replace(b'14', b'014')):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                test_vm.gmac_history.check_rx_owner_history(bad)

    def test_rx_gate_history(self):
        good = b'rxgate=v1 refused=5 stopped=6 opens=18 injected=9 closes=27'
        self.assertEqual(test_vm.gmac_history.check_rx_gate_history(good), (18, 9, 27))
        for bad in (b'', good + b'\n' + good, good + b' extra=1',
                    good.replace(b'refused=5', b'refused=4'),
                    good.replace(b'stopped=6', b'stopped=5'),
                    good.replace(b'injected=9 closes=27', b'injected=8 closes=26'),
                    good.replace(b'18', b'018'), good.replace(b'27', b'26'),
                    good.replace(b'18', b'4294967296')):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                test_vm.gmac_history.check_rx_gate_history(bad)

    def test_rx_ring_history(self):
        good = b'rxring=v2 probes=26 retained=26 cursor=2 writes=120 bases=90 samples=201'
        with redirect_stdout(StringIO()):
            test_vm.gmac_history.check_rx_ring_history(good + b'\r\n')
        for bad in (b'', good + b'\n' + good, good + b' extra=0',
                    good.replace(b'probes=26', b'probes=25'),
                    good.replace(b'retained=26', b'retained=25'),
                    good.replace(b'cursor=2', b'cursor=1'),
                    good.replace(b'90', b'090'), good.replace(b'90', b'0'),
                    good.replace(b'120', b'90'), good.replace(b'201', b'89'),
                    good.replace(b'201', b'4294967296')):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                test_vm.gmac_history.check_rx_ring_history(bad)

    def test_rx_fence_history(self):
        good = b'rxfence=v1 retained=6 confirmed=100'
        with redirect_stdout(StringIO()):
            test_vm.gmac_history.check_rx_fence_history(good + b'\r\n')
        for bad in (b'', good + b'\n' + good, good + b' extra=0',
                    good.replace(b'retained=6', b'retained=5'),
                    good.replace(b'100', b'0100'), good.replace(b'100', b'5'),
                    good.replace(b'100', b'4294967296')):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                test_vm.gmac_history.check_rx_fence_history(bad)

    def test_rx_irq_history(self):
        good = (b'rxirq=v1 refused=2 enabled=80 disabled=80 samples=201 '
                b'ack=100 shared=30 lan=40')
        with redirect_stdout(StringIO()):
            test_vm.gmac_history.check_rx_irq_history(good + b'\r\n')
        for bad in (b'', good + b'\n' + good, good + b' extra=0',
                    good.replace(b'refused=2', b'refused=1'),
                    good.replace(b'enabled=80', b'enabled=080'),
                    good.replace(b'disabled=80', b'disabled=79'),
                    good.replace(b'201', b'200'), good.replace(b'201', b'4294967296'),
                    good.replace(b'shared=30', b'shared=0'),
                    good.replace(b'lan=40', b'lan=29'),
                    good.replace(b'ack=100', b'ack=29')):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                test_vm.gmac_history.check_rx_irq_history(bad)

    def test_supply_gpio_history(self):
        good = (b'gpio=v2 latched=1 refused=12 on=100 off=100 holds=150 '
                b'power_samples=301 inhibit_samples=350')
        with redirect_stdout(StringIO()):
            test_vm.check_supply_gpio(good + b'\r\n')
        for bad in (b'', good + b'\n' + good, good + b' extra=0',
                    good.replace(b'latched=1', b'latched=0'),
                    good.replace(b'refused=12', b'refused=11'),
                    good.replace(b'on=100', b'on=0100'),
                    good.replace(b'off=100', b'off=99'),
                    good.replace(b'100', b'70'),
                    good.replace(b'holds=150', b'holds=99'),
                    good.replace(b'301', b'200'), good.replace(b'350', b'150'),
                    good.replace(b'350', b'4294967296')):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                test_vm.check_supply_gpio(bad)

    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.host = Path(folder.name)/'host.log'
        self.guest = Path(folder.name)/'console.log'
        self.header = (b'RAM CRC32 1234abcd | load/entry 0x81000000 | Linux 0x80100000\n'
                       b'Guest log during test: ' + bytes(self.guest) + b'\n')
        self.output = b'UF_ONU_VM_OK\r\n[  290.033968] reboot: Power down\r\n'
        self.host.write_bytes(self.header)
        self.guest.write_bytes(self.output)
        image = patch.object(test_vm.offline, 'report', return_value={'crc32': '1234abcd'})
        image.start()
        self.addCleanup(image.stop)

    def stop_console(self):
        return b'irqstop=v1 attached=3 retained=8 released=3 stops=2 reopened=1 last=6\r\n' + self.output

    def test_window_capture_version(self):
        before = self.drain_console()
        group = b'gemwindow=v1\r\n' * 3
        test_vm.check_gem_version(before, test_vm.STOP_FORMAT)
        test_vm.check_gem_version(before + group, test_vm.CAPTURE_FORMAT)
        for bad in (before, group + before, before + group * 2, before + b'extra\n' + group,
                    before + group.replace(b'gemwindow', b'other', 1), before * 2 + group):
            with self.assertRaisesRegex(RuntimeError, 'GEM windows'):
                test_vm.check_gem_version(bad, test_vm.CAPTURE_FORMAT)
        with self.assertRaisesRegex(RuntimeError, 'GEM windows'):
            test_vm.check_gem_version(before + group, test_vm.STOP_FORMAT)
        self.host.write_bytes(test_vm.STOP_FORMAT + b'\n' + self.header + test_vm.console_stamp(self.output))
        dest = self.host.with_name('gem.json')
        with redirect_stdout(StringIO()) as stream, self.assertRaisesRegex(RuntimeError, 'predates'):
            test_vm.replay_guest(self.host, self.guest, gem_record=dest)
        self.assertFalse(dest.exists() or stream.getvalue())

    def test_engine_history(self):
        base = Path(test_vm.HERE).parent
        crc = '21d1b9a1'
        raw, traffic, series = [(base/f'GEM-{k}{crc}.{ext}').read_bytes()
                                for k, ext in (('', 'json'), ('TRAFEGO-', 'json'), ('RETOMADAS-', 'zip'))]
        route = test_vm.gem_history.guest_route(crc)
        verify = test_vm.gem_history.verify
        rows = verify(raw, crc, traffic, series, route)
        self.assertEqual(len(rows), 3)
        original = json.loads(raw)['retomadas']
        for i, data in enumerate(rows):
            window = original[i]
            for key, value in data.items():
                # Collapse timing onto an invalid boundary, or change one identity field.
                bad = {'start': window['retirada_ns'], 'end': window['trafego_ns'],
                       'first': data['start'] - 1, 'last': data['end'] + 1}.get(key, value+1)
                doc = json.loads(raw)
                doc['retomadas'][i]['motor'] = window['motor'].replace(f' {key}={value}', f' {key}={bad}')
                with self.subTest(i=i, key=key), self.assertRaises(ValueError):
                    verify(json.dumps(doc), crc, traffic, series, route)
            for key in ('trafego_ns', 'retirada_ns'):
                doc = json.loads(raw)
                doc['retomadas'][i][key] += 1
                with self.assertRaises(ValueError):
                    verify(json.dumps(doc), crc, traffic, series, route)
        for rows in (original[1:], original[::-1], original + original, [original[0]] * 3):
            with self.assertRaises(ValueError):
                verify(json.dumps(dict(json.loads(raw), retomadas=rows)), crc, traffic, series, route)
        for broken in (traffic + b' ', (base/'gpon/exemplo-trafego.json').read_bytes()):
            with self.assertRaises(ValueError):
                verify(raw, crc, broken, series, route)
        for key, val in (('sid_rx', 52), ('fila_us', 3), ('vlans', [])):
            with self.assertRaises(ValueError):
                verify(raw, crc, traffic, series, dict(route, **{key: val}))
        with self.assertRaises(ValueError):
            verify(raw, crc, traffic, (base/f'QEMU-{crc}.zip').read_bytes(), route)

    def test_irq_stop_version(self):
        prefix = (self.tx_console() + self.feedback_console() + self.sid_console() +
                  self.clean_console() + self.irq_console() + self.drain_console())
        marker = self.stop_console().splitlines(keepends=True)[0]
        variants = [b'', marker+marker, marker.replace(b'v1', b'v2')]
        variants.extend(marker.replace(field, field+b'0') for field in marker.split()[1:])
        for version, line in [(test_vm.DRAIN_FORMAT, marker),
                              *((test_vm.CAPTURE_FORMAT, v) for v in variants)]:
            console = prefix + line + self.output
            self.host.write_bytes(version + b'\n' + self.header + test_vm.console_stamp(console))
            self.guest.write_bytes(console)
            with patch.object(test_vm, 'validated_exports') as publish:
                with self.assertRaisesRegex(RuntimeError, 'GMAC stop'):
                    test_vm.replay_guest(self.host, self.guest)
                publish.assert_not_called()
        old = prefix + self.output
        self.host.write_bytes(test_vm.DRAIN_FORMAT + b'\n' + self.header + test_vm.console_stamp(old))
        self.guest.write_bytes(old)
        with redirect_stdout(StringIO()), patch.object(test_vm, 'validated_exports') as publish:
            test_vm.replay_guest(self.host, self.guest)
            publish.assert_called_once()

    def test_console_pair_exclusive_and_replayable(self):
        lab = self.guest.parent
        folder = lab / 'new run'
        recorded = (self.tx_console() + self.feedback_console() + self.sid_console() +
                    self.clean_console() + self.irq_console() + self.drain_console() +
                    b'gemwindow=v1\r\n' * 3 + b'tcpacct=v1\r\n' * 11 + self.management_console() + self.stop_console())
        header, console = folder / 'host.log', folder / 'console.log'
        with test_vm.guest_console(lab, '1234abcd', folder) as output:
            self.assertEqual(folder.stat().st_mode & 0o077, 0)
            output.write(recorded)
            output.flush()
            with self.assertRaises(FileExistsError), test_vm.guest_console(lab, '1234abcd', folder):
                self.fail('a concurrent writer was admitted')
            output.seek(0)
            self.assertEqual(output.read(), recorded)
        digest = hashlib.sha256(recorded).hexdigest()
        self.assertEqual(header.read_bytes(), test_vm.CAPTURE_FORMAT + b'\n' +
                         self.header.replace(bytes(self.guest), bytes(console)) +
                         f'Guest console bytes={len(recorded)} sha256={digest}\n'.encode())
        self.assertEqual(console.read_bytes(), recorded)
        with patch.object(test_vm, 'validated_exports') as verify, redirect_stdout(StringIO()):
            test_vm.replay_guest(header, console)
            verify.assert_called_once_with(recorded, '1234abcd', gmac=None, scheduler=None,
                                           endpoints=None, omci=None, descriptors=None, signal_record=None,
                                           gem_record=None, require_current=True, verify_exports=False)
        with self.assertRaises(FileExistsError), test_vm.guest_console(lab, '1234abcd', folder):
            self.fail('an existing capture was reused')
        self.assertEqual(console.read_bytes(), recorded)
        with self.assertRaises(FileExistsError), test_vm.guest_console(lab, '1234abcd'):
            self.fail('an existing log was reused')
        self.assertEqual(self.guest.read_bytes(), self.output)

    def test_console_content_bound_before_export(self):
        output = (self.tx_console() + self.feedback_console() + self.sid_console() +
                  self.clean_console() + self.irq_console() + self.drain_console() + self.stop_console())
        prefix = test_vm.CAPTURE_FORMAT + b'\n' + self.header
        stamp = test_vm.console_stamp(output)
        host = prefix + stamp
        other = output.replace(b'active=2755', b'active=2756')
        self.assertEqual(len(output), len(other))
        self.assertNotEqual(output, other)
        test_vm.gmac_history.check_tx_feedback(other)
        bad = ((host, other), (host, output.replace(b'\r\n', b'\n')),
               (host, b'extra\n'+output), (prefix, output), (host+stamp, output),
               (host[:-1], output), (host.replace(b'bytes=', b'bytes=0'), output),
               (host.replace(b'sha256=', b'sha256=0'), output),
               (host.replace(test_vm.CAPTURE_FORMAT, test_vm.TX_FORMAT), output),
               (host.replace(b'console.log', b'other.log'), output),
               (host.replace(b'1234abcd', b'1234abce'), output))
        with patch.object(test_vm, 'validated_exports') as publish:
            for header, data in bad:
                self.host.write_bytes(header)
                self.guest.write_bytes(data)
                with self.subTest(header=header, data=data), self.assertRaisesRegex(RuntimeError, 'Host log'):
                    test_vm.replay_guest(self.host, self.guest)
            publish.assert_not_called()
            # A matching digest does not qualify a malformed guest summary.
            short = self.drain_console() + self.stop_console()
            self.host.write_bytes(prefix + test_vm.console_stamp(short))
            self.guest.write_bytes(short)
            with self.assertRaisesRegex(RuntimeError, 'OMCC TX feedback'):
                test_vm.replay_guest(self.host, self.guest)
            publish.assert_not_called()

    def test_verify_session_files_without_rewriting(self):
        trials = [{'crc32': '1234abcd', 'motivo': 'signal'}]
        paths = {name+'_path': self.host.with_name(name) for name in ('traffic', 'queue', 'recovery')}
        test_vm.session_exports(trials, b'traffic', b'queues', **paths)
        originals = {p: (p.read_bytes(), p.stat().st_mtime_ns) for p in paths.values()}
        test_vm.session_exports(trials, b'traffic', b'queues', verify_exports=True, **paths)
        for path in paths.values():
            data, mtime = originals[path]
            self.assertEqual(path.stat().st_mtime_ns, mtime)
            with self.assertRaises(FileExistsError):
                test_vm.emit_export(path, data, False)
            for bad in (data[:-1], data + b'!', bytes([data[0] ^ 1]) + data[1:]):
                path.write_bytes(bad)
                with self.assertRaises(ValueError):
                    test_vm.session_exports(trials, b'traffic', b'queues', verify_exports=True, **paths)
                self.assertEqual(path.read_bytes(), bad)
            path.write_bytes(data)
        missing = self.host.with_name('absent')
        with self.assertRaises(ValueError):
            test_vm.session_exports(trials, b'traffic', b'queues', queue_path=missing, verify_exports=True)
        self.assertFalse(missing.exists())

    def test_verify_replay_files_without_rewriting(self):
        trials = [{'crc32': '1234abcd', 'motivo': 'signal'}]
        files = {name: self.host.with_name(name) for name in
                 ('gmac', 'endpoints', 'scheduler', 'omci', 'descriptors', 'signal_record')}
        with patch.object(test_vm, 'check_guest', return_value=(trials, b'traffic', b'endpoints')), \
                patch.object(test_vm, 'queue_capture', return_value=b'{}'), \
                patch.object(test_vm.gmac_history, 'export', return_value=b'gmac'), \
                patch.object(test_vm.scheduler_history, 'export', return_value=b'scheduler'), \
                patch.object(test_vm.omci_history, 'export', return_value=b'omci'), \
                patch.object(test_vm.descriptor_history, 'export', return_value=b'descriptors'), \
                patch.object(test_vm.signal_history, 'export', return_value=b'signal_record'), \
                redirect_stdout(StringIO()):
            test_vm.replay_guest(self.host, self.guest, **files)
            test_vm.replay_guest(self.host, self.guest, verify_exports=True, **files)
            for name, path in files.items():
                self.assertEqual(path.read_bytes(), name.encode())
                path.write_bytes(b'other')
                with self.subTest(name=name), self.assertRaises(ValueError):
                    test_vm.replay_guest(self.host, self.guest, verify_exports=True, **files)
                self.assertEqual(path.read_bytes(), b'other')
                path.write_bytes(name.encode())

    def test_incomplete_console_retained(self):
        lab = self.guest.parent
        folder = lab / 'interrupted'
        with self.assertRaises(InterruptedError):
            with test_vm.guest_console(lab, '1234abcd', folder) as output:
                output.write(b'boot only\r\n')
                raise InterruptedError
        with self.assertRaisesRegex(RuntimeError, 'shutdown'):
            test_vm.replay_guest(folder / 'host.log', folder / 'console.log')
        self.assertEqual((folder / 'console.log').read_bytes(), b'boot only\r\n')
        with self.assertRaises(ValueError), test_vm.guest_console(lab, '1234abcd', lab / 'line\nbreak'):
            self.fail('a line break in the console path was allowed')
        alias = lab / 'existing'
        alias.symlink_to(folder, target_is_directory=True)
        with self.assertRaises(FileExistsError), test_vm.guest_console(lab, '1234abcd', alias):
            self.fail('a symlink was admitted as a new capture')

    def test_full_validation_and_queue_check_still_run(self):
        trials = [{'crc32': '1234abcd'}]
        with patch.object(test_vm, 'check_guest', return_value=(trials, b'traffic', b'endpoints')) as verify, \
                patch.object(test_vm, 'queue_capture', return_value=b'queues') as capture:
            result = test_vm.replay_guest(self.host, self.guest)
            self.assertEqual(result, (trials, b'traffic', b'queues'))
            verify.assert_called_once_with(self.output)
            capture.assert_called_once_with(self.output, '1234abcd')
            trials[0]['crc32'] = 'ffffffff'
            with self.assertRaisesRegex(RuntimeError, 'RAM image changed'):
                test_vm.replay_guest(self.host, self.guest)
            capture.assert_called_once()
        # A success marker by itself cannot satisfy the guest checks.
        with self.assertRaisesRegex(RuntimeError, 'Guest verification failed'):
            test_vm.replay_guest(self.host, self.guest)

    def test_header_matches_exact_console_and_image(self):
        for header in (b'', self.header*2, self.header + b'extra\n',
                       self.header.replace(b'1234abcd', b'1234abce'),
                       self.header.replace(b'console.log', b'other.log')):
            self.host.write_bytes(header)
            with self.assertRaisesRegex(RuntimeError, 'Host log'):
                test_vm.replay_guest(self.host, self.guest)

    def test_incomplete_or_mixed_guest_rejected(self):
        with self.assertRaisesRegex(RuntimeError, 'failed test before shutdown'):
            test_vm.check_shutdown(b'IP test failed\nUF_ONU_VM_FAILED\r\nreboot: Power down\r\n')
        for log in (b'', self.output*2, self.output.splitlines()[0], self.output + b'trailing',
                    b'UF_ONU_VM_FAILED\n' + self.output, self.output.replace(b'Power down', b'panic')):
            self.guest.write_bytes(log)
            with self.assertRaisesRegex(RuntimeError, 'shutdown'):
                test_vm.replay_guest(self.host, self.guest)


if __name__ == '__main__':
    unittest.main()
