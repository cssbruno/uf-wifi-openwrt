"""Tests run with a pseudo-terminal only. No router or network is accessed."""
import os
import json
from itertools import product
from pathlib import Path
import pty
import select
import shutil
import stat
import struct
import subprocess
import tempfile
import termios
import unittest
from unittest.mock import Mock, patch
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import EXAMPLES, GPON, INCLUDES, TESTS, requires_dtb, requires_ram

import capture
import verify
import image as firmware
import offline


# Every offline.py comparison verifies the local RAM image and DTB first.
class ProtectionTests(unittest.TestCase):
    def setUp(self):
        self.raw = (EXAMPLES/'protection.json').read_bytes()
        self.case = json.loads(self.raw)
        self.crc = self.case['crc32']
        self.trials = self.case['trials']

    def check(self, **change):
        return offline.check_protection(dict(self.case, **change), self.crc, offline._guard)

    def test_seven_traces(self):
        result, issues = self.check()
        self.assertEqual(issues, [])
        self.assertEqual(result['source'], 'simulation')
        trials = result['trials']
        self.assertEqual(result['format'], 'v3')
        self.assertEqual([t['events'] for t in trials.values()], [9, 11, 9, 9, 10, 12, 13])
        self.assertEqual(trials['reset']['intervals_us'],
                         {'startup_max': 179, 'settling_min': 71, 'shutdown_max': 35})
        for name in ('i2c_error', 'power_loss'):
            self.assertEqual(trials[name]['intervals_us']['shutdown_max'], 54)
            self.assertEqual(trials[name]['controller_stop_max_us'], 35)
        self.assertTrue(self.check(crc32='ffffffff')[1])
        for flag in ('same_boot', 'independent_feedback', 'inhibit_continuous'):
            for status in (False, None):
                self.trials['start'][flag] = status
                self.assertTrue(self.check()[1])
                self.trials['start'][flag] = True

    def test_gpio_return_windows(self):
        result, issues = self.check()
        self.assertFalse(result['gpio_reported'])
        self.assertFalse(issues)
        for name, trial in result['trials'].items():
            self.assertEqual(trial['power_feedback_us'],
                             dict(present_max=29, absent_max=14 if name.startswith('dma_') else 19,
                                  missing_before_cutoff=name == 'power_loss'))
        passed = 0
        for rise, fall, poll in product([28, 29, 30, 31], [14, 18, 19, 20, 21], [1, 14, 20, 21, 30]):
            result, issues = self.check(gpio=dict(rise_us=rise, fall_us=fall, poll_us=poll))
            self.assertTrue(result['gpio_reported'])
            self.assertEqual(not issues, rise > 29 and fall > 19 and poll <= min(rise, fall))
            passed += not issues
        self.assertEqual(passed, 14)
        for e in self.trials['power_loss']['events']:
            if e['event'] == 'turn_off':
                e['powered'] = None
        result, issues = self.check()
        self.assertTrue(issues)
        self.assertIsNone(result['trials']['power_loss']['power_feedback_us']['missing_before_cutoff'])

    def test_gpio_settings(self):
        config = dict(poll_us=2, rise_us=30, fall_us=20)
        for key in config:
            for bad in (True, -1, 0, 1 << 32, '20', 1.0):
                with self.assertRaises(ValueError):
                    self.check(gpio=dict(config, **{key: bad}))
            self.assertIn(key, ' '.join(self.check(gpio=dict(config, **{key: None}))[1]))
        for invalid in (None, {}, {'poll_us': 1}, dict(config, extra=1)):
            with self.assertRaises(ValueError):
                self.check(gpio=invalid)
        del self.case['controller']
        with self.assertRaises(ValueError):
            self.check(protection='v2', gpio=config)

    def test_v1_and_v2_are_distinct(self):
        with self.assertRaises(ValueError):
            self.check(protection='v2')
        del self.case['controller']
        self.case['protection'] = 'v2'
        with self.assertRaises(ValueError):
            self.check()
        for trial in self.trials.values():
            trial['events'] = [e for e in trial['events']
                                if e['event'] not in ('stop_started', 'cutoff_observed')]
        summary, issues = self.check()
        self.assertFalse(issues)
        self.assertEqual(summary['format'], 'v2')
        self.assertEqual(sum(t['events'] for t in summary['trials'].values()), 59)
        self.assertNotIn('controller_stop_max_us', summary['trials']['reset'])
        self.assertEqual(summary['trials']['reset']['intervals_us']['shutdown_max'], 29)
        original = {k: v for k, v in self.trials.items() if not k.startswith('dma_')}
        result, issues = self.check(protection='v1', trials=original)
        self.assertEqual(issues, [])
        self.assertEqual(set(result['trials']), {'start', 'reset', 'i2c_error', 'power_loss'})
        with self.assertRaises(ValueError):
            self.check(protection='v1')
        for key in self.trials.keys() - original.keys():
            with self.assertRaises(ValueError):
                self.check(trials={k: v for k, v in self.trials.items() if k != key})

    def test_startup_dma_cutoff(self):
        result, issues = self.check()
        self.assertFalse(issues)
        names = ['dma_before_reset', 'dma_after_reset', 'dma_before_o2']
        for name, start in zip(names, (154, 189, 202)):
            self.assertEqual(result['trials'][name]['intervals_us'],
                             dict(startup_max=start, settling_min=71, shutdown_max=36))
            trial = self.trials[name]
            for guard in ['guard=idle last=irq phase=0 trips=1', 'guard=idle last=dma phase=2 trips=1',
                          'guard=idle last=dma phase=0 trips=2', 'guard=blocked last=dma phase=0 trips=1']:
                changed = dict(self.trials, **{name: dict(trial, guard_after=guard)})
                self.assertTrue(self.check(trials=changed)[1])
            for other in names:
                if other != name:
                    with self.assertRaises(ValueError):
                        self.check(trials=dict(self.trials, **{name: self.trials[other]}))
            # The delay before the command counts towards the shutdown
            # limit. A fast acknowledgement alone cannot pass this check.
            events = trial['events']
            t = events[-5]['us']
            for e, delay in zip(events[-4:], (50, 60, 66, 72)):
                e['us'] = t + delay
            issues = self.check()[1]
            self.assertTrue(any(name + ' · ' in err and 'shutdown_max' in err for err in issues))
            self.assertNotIn('shutdown_timeout_us', ' '.join(issues))
            for e, delay in zip(events[-4:], (6, 12, 22, 32)):
                e['us'] = t + delay

    def test_every_checkpoint(self):
        for name, trial in self.trials.items():
            for row in trial['events']:
                for key in ('tx_inhibited', 'powered', 'us'):
                    original = row[key]
                    for bad in (None, 10000 if key == 'us' else not original):
                        row[key] = bad
                        self.assertTrue(self.check()[1], (name, row['event'], key, bad))
                    row[key] = original
        self.assertEqual(self.check()[1], [])

    def test_uncertain_timing(self):
        limits = {'settling_min': 65, 'startup_max': 1000, 'shutdown_max': 54}
        self.assertEqual(self.check(limits_us=limits)[1], [])
        for key, beyond in zip(limits, (66, 999, 53)):
            for bad in (beyond, None):
                self.assertTrue(self.check(limits_us=dict(limits, **{key: bad}))[1])
        for uncertainty in (None, 10):
            summary, issues = self.check(uncertainty_us=uncertainty)
            self.assertTrue(issues)
            self.assertNotIn('intervals_us', summary['trials']['reset'])
        for invalid in (True, -1, 1.1, '0', 1 << 63):
            with self.assertRaises(ValueError):
                self.check(uncertainty_us=invalid)

    def test_driver_timing_contract(self):
        cfg = self.case['controller']
        for key in cfg:
            for bad in (True, -1, 0, '1', 1.5, 1 << 32):
                with self.assertRaises(ValueError):
                    self.check(controller=dict(cfg, **{key: bad}))
            self.assertIn(key, ' '.join(self.check(controller=dict(cfg, **{key: None}))[1]))
            with self.assertRaises(ValueError):
                self.check(controller={k: v for k, v in cfg.items() if k != key})
        for invalid in (None, {}, dict(cfg, extra=1)):
            with self.assertRaises(ValueError):
                self.check(controller=invalid)
        for key, bad in (('settle_us', 59), ('startup_timeout_ms', 2), ('shutdown_timeout_us', 71)):
            self.assertIn('documented limit · ' + key, ' '.join(self.check(controller=dict(cfg, **{key: bad}))[1]))
        self.assertIn('does not fit', ' '.join(self.check(controller=dict(cfg, settle_us=1000))[1]))
        with self.assertRaises(ValueError):
            self.check(limits_us=dict(self.case['limits_us'], settling_min=0))

    def test_driver_time_boundaries(self):
        cfg = dict(self.case['controller'], settle_us=71, shutdown_timeout_us=35)
        self.assertFalse(self.check(controller=cfg)[1])
        for field, bad in (('settle_us', 72), ('shutdown_timeout_us', 34)):
            self.assertIn(field, ' '.join(self.check(controller=dict(cfg, **{field: bad}))[1]))
        # The controller must still be inside the startup window at the
        # last checkpoint. Include uncertainty on both ends.
        for e in self.trials['start']['events'][4:]:
            e['us'] += 870
        self.assertFalse(self.check()[1])
        for e in self.trials['start']['events'][4:]:
            e['us'] += 1
        self.assertEqual(self.check()[1], ['start · Startup reached startup_timeout_ms'])

    def test_documented_driver_and_observed_time_windows(self):
        # For these seven traces the tightest adjusted observations are
        # 71 us before staging and 35 us from stop entry to final feedback.
        # Only one whole millisecond fits the 1200 us external maximum.
        maximum = (1 << 32) - 1
        settle = [1, 59, 60, 61, 64, 70, 71, 72, 999, 1000, 1001, maximum]
        startup = [1, 2, maximum]
        cutoff = [1, 29, 30, 31, 34, 35, 36, 69, 70, 71, maximum]
        for low, budget, high in product(settle, startup, cutoff):
            cfg = dict(settle_us=low, startup_timeout_ms=budget, shutdown_timeout_us=high)
            expected = 60 <= low <= 71 and budget == 1 and 35 <= high <= 70
            self.assertEqual(not self.check(controller=cfg)[1], expected, cfg)

    def test_two_distinct_off_observations(self):
        for trial in self.trials.values():
            first, last = trial['events'][-2:]
            for key in ('us', 'event'):
                original = last[key]
                last[key] = first[key]
                if key == 'us':
                    self.assertIn('Time order', ' '.join(self.check()[1]))
                else:
                    with self.assertRaises(ValueError):
                        self.check()
                last[key] = original
        self.assertFalse(self.check()[1])

    def test_first_trip(self):
        for invalid in ('guard=blocked last=profile phase=0 trips=1',
                        'guard=running last=profile phase=0 trips=1',
                        'guard=idle last=shutdown phase=0 trips=1',
                        'guard=idle last=profile phase=2 trips=1',
                        'guard=idle last=profile phase=0 trips=2',
                        'guard=idle last=none phase=0 trips=0'):
            self.trials['i2c_error']['guard_after'] = invalid
            self.assertTrue(self.check()[1])
        row = self.trials['i2c_error']
        row['guard_before'] = row['guard_after'] = 'guard=idle last=profile phase=0 trips=4294967295'
        self.assertIn('saturated', ' '.join(self.check()[1]))
        row['guard_before'] = 'guard=idle last=profile phase=0 trips=4294967294'
        self.assertIn('saturated', ' '.join(self.check()[1]))
        row['guard_before'] = 'guard=blocked last=shutdown phase=0 trips=4294967294'
        self.assertTrue(self.check()[1])

    def test_strict_protection(self):
        for change in ({'extra': 1}, {'source': 'network'}, {'trials': {}},
                       {'limits_us': {}}, {'protection': 'v4'}):
            with self.assertRaises(ValueError):
                self.check(**change)
        for key, value in (('us', True), ('powered', 0), ('tx_inhibited', 'yes'),
                           ('event', 'turn_off'), ('extra', [])):
            case = json.loads(self.raw)
            case['trials']['reset']['events'][0][key] = value
            with self.assertRaises(ValueError):
                self.check(**case)
        self.trials['start']['events'].pop()
        with self.assertRaises(ValueError):
            self.check()

    @requires_ram
    def test_protection_cli(self):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root)/'trace.json'
            cmd = ['python3', '-B', firmware.HERE/'offline.py', '--protection', path, '--json']
            for raw, extra, expected in (
                (self.raw, [], 0), (self.raw.replace(self.crc.encode(), b'ffffffff'), [], 1),
                (self.raw.replace(b'"protection":', b'"private":"HIDDEN_DATA","protection":'), [], 2),
                (self.raw.replace(b'"us": 0', b'"us": 0, "us": 1'), [], 2),
                (self.raw, ['--measurements', path], 2),
            ):
                path.write_bytes(raw)
                result = subprocess.run([*cmd, *extra], capture_output=True)
                self.assertEqual(result.returncode, expected)
                self.assertNotIn(b'HIDDEN_DATA', result.stdout + result.stderr)
                if expected != 2:
                    record = json.loads(result.stdout)
                    self.assertFalse(record['physical_trial'])
                    self.assertEqual(record['protection']['source'], 'simulation')
                    self.assertEqual(bool(record['differences']), bool(expected))


class ServiceTests(unittest.TestCase):
    def lan_example(self):
        return json.loads((EXAMPLES/'lan.json').read_bytes())

    def test_lan_directions_and_thresholds(self):
        doc = self.lan_example()
        crc = doc['crc32']
        doc['ports'].reverse()
        summary, issues = offline.check_lan(doc, crc)
        self.assertEqual(issues, [])
        self.assertEqual([p['connector'] for p in summary['ports']], [1, 2, 3, 4])
        self.assertEqual(summary['ports'][0]['before']['pc_to_onu']['mbps'], 80)
        for port in doc['ports']:
            for when in ('before', 'after'):
                for key in ('pc_to_onu', 'onu_to_pc'):
                    sample = port[when][key]
                    original = sample.copy()
                    # One loss in 10,000 and exactly 50 Mbit/s both pass.
                    sample.update(received=9999, duration_us=1599840)
                    self.assertEqual(offline.check_lan(doc, crc)[1], [])
                    for changes, message in ((dict(received=9998), 'Loss'), (dict(duration_us=1599841), 'throughput'),
                                             (dict(duration_us=79999), 'capacity')):
                        port[when][key] = dict(sample, **changes)
                        errors = offline.check_lan(doc, crc)[1]
                        self.assertTrue(any(key in e and when in e and message in e for e in errors))
                    port[when][key] = original

    def test_lan_mapping_and_recovery(self):
        doc = self.lan_example()
        crc = doc['crc32']
        self.assertTrue(offline.check_lan(doc, 'ffffffff')[1])
        a, b = doc['ports'][:2]
        for target, changes in [(a, {'connector': b['connector'], 'port': b['port'], 'phy': b['phy'],
                                     'outage_confirmed': None, 'return_ms': 5001, 'frames_outside_port': 1}),
                                (a['after'], {'speed_mbps': 100, 'duplex': 'half', 'gmac': None,
                                               'errors': 1, 'discards': 1}),
                                (doc['limits'], dict.fromkeys(doc['limits']))]:
            for key, bad in changes.items():
                original = target[key]
                target[key] = bad
                self.assertTrue(offline.check_lan(doc, crc)[1], key)
                target[key] = original
        a['return_ms'] = 5000
        self.assertFalse(offline.check_lan(doc, crc)[1])

    def test_lan_strict_fields(self):
        doc = self.lan_example()
        port = doc['ports'][0]
        sample = port['before']['pc_to_onu']
        for target, changes in [(doc, {'ports': doc['ports'][:3], 'payload_bytes': True, 'source': 'internet'}),
                                (port, {'port': 'wan', 'phy': -1, 'outage_confirmed': 1, 'return_ms': 0}),
                                (sample, {'sent': 0, 'received': 10001, 'duration_us': 1.5}),
                                (doc['limits'], {'loss_max_ppm': 1000001})]:
            for key, bad in changes.items():
                original = target[key]
                target[key] = bad
                with self.subTest(key=key), self.assertRaises(ValueError):
                    offline.check_lan(doc, doc['crc32'])
                target[key] = original

    @requires_ram
    def test_lan_monitor_pairing(self):
        doc = self.lan_example()
        with tempfile.TemporaryDirectory() as tmp:
            matrix = Path(tmp)/'matrix.json'
            ports = []
            counts = dict(rx_packets=4, tx_packets=5, rx_errors=0, tx_errors=0, rx_dropped=0, tx_dropped=0)
            for i in range(4):
                path = Path(tmp)/f'lan{i+1}.json'
                path.write_text(json.dumps(dict(
                    driver='UF-WIFI GPON monitor v3', image_sha256=firmware.sha(firmware.IMAGE.read_bytes()),
                    samples=[dict(link_mask=1 << i, active_mask=47, forced_mask=0)] * 3,
                    ethernet=dict(verified=True, port=f'lan{i+1}', speed_mbps=1000, duplex='full',
                                  requested=3, received=3, pc=counts, board=counts,
                                  gmac_before='matched', gmac_after='matched'))))
                ports.append(path)
            cmd = ['python3', '-B', firmware.HERE/'offline.py', '--json', '--lan-matrix', matrix]
            for extra, status in (([], 0), (['--ports', *ports], 0), (['--ports', *ports[1:]], 1),
                                  (['--bench-return', matrix], 2)):
                matrix.write_text(json.dumps(doc))
                run = subprocess.run(cmd + extra, capture_output=True)
                self.assertEqual(run.returncode, status, run.stderr)
                if status != 2:
                    parsed = json.loads(run.stdout)
                    self.assertFalse(parsed['physical_trial'])
                    self.assertEqual(parsed['lan_matrix']['ports_checked'], bool(extra) and not status)
            for when in ('before', 'after'):
                doc['ports'][0][when]['duplex'] = 'half'
            matrix.write_text(json.dumps(doc))
            run = subprocess.run(cmd + ['--ports', *ports], capture_output=True)
            self.assertEqual(run.returncode, 1)
            self.assertIn('Negotiation', ' '.join(json.loads(run.stdout)['differences']))
            matrix.write_text(json.dumps(dict(doc, extra='DO_NOT_PUBLISH')))
            run = subprocess.run(cmd, capture_output=True)
            self.assertEqual(run.returncode, 2)
            self.assertNotIn(b'DO_NOT_PUBLISH', run.stdout + run.stderr)

    def traffic_example(self):
        path = EXAMPLES/'traffic.json'
        doc = json.loads(path.read_bytes())
        return doc, doc['crc32']

    def test_duplex_measurements(self):
        doc, crc = self.traffic_example()
        summary, errors = offline.compare_traffic(json.dumps(doc), crc)
        self.assertEqual(errors, [])
        self.assertEqual(summary['source'], 'qemu')
        self.assertFalse(summary['series_checked'])
        self.assertEqual(len(summary['rounds']), 11)
        self.assertEqual(summary['dns_queries'], 14)
        self.assertEqual(summary['udp_echoes'], 352)
        for row in summary['rounds']:
            self.assertEqual(row['mtu_ipv4'], 1500)
            self.assertEqual(row['udp_duplex']['bytes_per_direction'], 26624)
            self.assertEqual(row['tcp_duplex']['bytes_per_direction'], 131072)
            self.assertGreaterEqual(min(row['tx_descriptors'], row['rx_frames']), 179)
        for protocol in ('tcp', 'udp'):
            tests = [r[protocol+'_duplex'] for r in summary['rounds']]
            expected = sum(r['bytes_per_direction'] for r in tests)*8000 / sum(r['duration_ns'] for r in tests)
            self.assertEqual(summary[protocol+'_duplex_mbps_per_direction'], round(expected, 3))
        self.assertEqual([(r['from_round'], r['to_round']) for r in summary['failures']], [(6, 7), (8, 9), (9, 10), (10, 11)])
        self.assertTrue(all(0 < f['closing_ns'] < f['resumption_ns'] for f in summary['failures']))

    def test_traffic_strict_format(self):
        doc, crc = self.traffic_example()
        rows = doc['readings']
        for invalid in (dict(doc, source='bench'), dict(doc, series_sha256=None), dict(doc, extra=True),
                        dict(doc, readings=rows[1:]), dict(doc, readings=rows+[rows[-1]]),
                        dict(doc, readings=rows+[None]), dict(doc, readings=rows+[None, 'extra']),
                        dict(doc, readings=[rows[0]+'\n', *rows[1:]]),
                        dict(doc, readings=rows[:4]+[[]]), dict(doc, readings=[*rows[:3], *rows[4:]])):
            with self.assertRaises(ValueError):
                offline.compare_traffic(json.dumps(invalid), crc)
        raw = json.dumps(doc)
        for old, new in (('bytes_each=131072', 'bytes_each=131071'), ('udp=32/32', 'udp=31/32'),
                         ('mtu=1500', 'mtu=1492'), ('rejected=1501', 'rejected=1499'),
                         ('management=unreachable', 'management=ok'), ('source=ok', 'source=bad'),
                         ('Path outage supply', 'Path outage los'), ('blocks=32', 'blocks=031'),
                         ('Path ready pon0 ', 'Path ready pon0.600 '), ('"format":', '"format": "v1","format":')):
            with self.subTest(old=old), self.assertRaises(ValueError):
                offline.compare_traffic(raw.replace(old, new, 1), crc)

    def check_traffic_changes(self, changes):
        import re
        doc, crc = self.traffic_example()
        raw = json.dumps(doc)
        for pattern, change, message in changes:
            altered, count = re.subn(pattern, change, raw, count=1)
            self.assertEqual(count, 1)
            self.assertNotEqual(altered, raw)
            with self.subTest(pattern=pattern):
                summary, issues = offline.compare_traffic(altered, crc)
                self.assertIn(message, ' '.join(issues))
                self.assertFalse(summary['series_checked'])

    def test_traffic_binding_and_queues(self):
        self.check_traffic_changes([
            (r'Path after binding=v1 epoch=\d+', 'Path after binding=v1 epoch=1', 'Lease changed'),
            (r'Path after ingress=v1 accepted=\d+', 'Path after ingress=v1 accepted=10', 'too low'),
            (r'Path after data=v1 posted=\d+', 'Path after data=v1 posted=1', 'wrong descriptor balance'),
            (r'pending=0', 'pending=1', 'wrong descriptor balance'),
            (r'busy=0', 'busy=1', 'wrong descriptor balance'),
            (r'accepted=\d+ stale=0', 'accepted=4294967295 stale=0', 'wrong descriptor balance'),
            (r'Guest WAN wan=v2 vid=600 ifindex=\d+', 'Guest WAN wan=v2 vid=600 ifindex=9', 'WAN'),
            (r'Guest DHCP 600 round=1 generation=\d+', 'Guest DHCP 600 round=1 generation=1', 'WAN'),
            (r'stale=1"', 'stale=0"', 'WAN'),
            (r'Lease renewed wan=v2 vid=600 ifindex=\d+', 'Lease renewed wan=v2 vid=600 ifindex=99', 'WAN')])

    def test_traffic_clock_and_dns(self):
        self.check_traffic_changes([
            (r'p95_ns=\d+', 'p95_ns=1', 'Traffic times'),
            (r'bytes_each=131072 ns=\d+', 'bytes_each=131072 ns=99999999999999', 'Traffic times'),
            (r'closed_ns=\d+', 'closed_ns=1', 'traffic window'),
            (r'start_ns=\d+', 'start_ns=1', 'traffic window'),
            (r'ifindex=\d+ management=', 'ifindex=999 management=', 'DNS reply'),
            (r'Path DNS pon0.600 stamp_ns=\d+', 'Path DNS pon0.600 stamp_ns=99999999999999', 'repeated query'),
            (r'Path ready pon0.303 dhcp=0 ifindex=\d+', 'Path ready pon0.303 dhcp=0 ifindex=6', 'reused')])

    def test_traffic_filters_and_recovery_boundaries(self):
        import traffic_report
        doc, crc = self.traffic_example()
        log = '\r\n'.join(['unrelated text', *doc['readings'], 'other console text']).encode()
        self.assertEqual(traffic_report.export(log, crc, b'zip')['readings'], doc['readings'])
        rows = traffic_report.decode(doc)
        for index in (5, 7, 8, 9):
            current, following = rows[index:index+2]
            trial = dict(before=dict(current['before'], wan=current['active']),
                         during=dict(current['after'], wan=current['last']),
                         after=dict(following['before'], wan=following['initial'],
                                     wan_active=following['active']))
            self.assertTrue(offline._match_outage(current, following, trial))
            for phase, field in (('before', 'wan'), ('during', 'wan'), ('after', 'wan_active'), ('after', 'onu')):
                altered = {**trial, phase: {**trial[phase], field: 'other'}}
                self.assertFalse(offline._match_outage(current, following, altered))
            trial['during']['data'] = current['before']['data']
            self.assertFalse(offline._match_outage(current, following, trial))

    @requires_ram
    def test_traffic_cli(self):
        doc, crc = self.traffic_example()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'traffic.json'
            command = ['python3', '-B', firmware.HERE/'offline.py', '--traffic', path, '--json']
            for data, extra, code in ((doc, [], 0), (dict(doc, crc32='ffffffff'), [], 1),
                                      (dict(doc, unexpected='PRIVATE_EXAMPLE'), [], 2),
                                      (doc, ['--compare', path], 2), (doc, ['--wan', path], 2)):
                path.write_text(json.dumps(data))
                run = subprocess.run([*command, *extra], capture_output=True)
                self.assertEqual(run.returncode, code, run.stderr)
                self.assertNotIn(b'PRIVATE_EXAMPLE', run.stdout + run.stderr)
                if code != 2:
                    result = json.loads(run.stdout)
                    self.assertFalse(result['physical_trial'])
                    self.assertEqual(result['crc32'], crc)
                    self.assertEqual(bool(result['differences']), bool(code))

    @staticmethod
    def descriptor_example():
        return json.loads((EXAMPLES/'descriptors.json').read_bytes())

    @staticmethod
    def current_descriptors(doc):
        """The same samples as the current driver writes them, with TX bit 27 clear."""
        def convert(row):
            if row['direction'] == 'rx':
                return dict(row)
            return dict(row, **{k: [f'{int(row[k][0], 16) & ~(1 << 27):08x}', *row[k][1:]]
                                for k in ('published', 'returned')})
        return dict(doc, format='v2', samples=[convert(row) for row in doc['samples']])

    def test_descriptor_fields(self):
        doc = self.descriptor_example()
        check = lambda sample: offline.check_descriptors(sample, doc['crc32'])[1]
        self.assertEqual(check(doc), [])
        # The words stay valid for the image that produced them, and only there.
        self.assertEqual(doc['format'], 'v1')
        self.assertTrue(check(dict(doc, format='v2')))
        current = self.current_descriptors(doc)
        self.assertEqual(check(current), [])
        self.assertTrue(check(dict(current, format='v1')))
        for extra, ok in ((3, False), (4, True), (5, False), (8, False)):
            samples = []
            for row in current['samples']:
                if row['direction'] == 'rx':
                    first, *rest = row['returned']
                    row = dict(row, returned=[f'{int(first, 16) + extra:08x}', *rest])
                samples.append(row)
            self.assertEqual(not check(dict(current, samples=samples)), ok)
        with self.assertRaises(ValueError):
            check(dict(doc, format='v3'))
        basic = dict(doc, extended=False, samples=doc['samples'][:2])
        self.assertEqual(check(basic), [])
        self.assertTrue(check(dict(basic, extended=True)))
        self.assertTrue(check(dict(doc, extended=False)))
        self.assertTrue(check(dict(doc, samples=[])))
        self.assertTrue(check(dict(doc, crc32=None)))
        for name, val in (('positions', 4), ('positions', 2049), ('step', 1980),
                          ('step', 2047), ('step', 4096), ('offset', 70)):
            rx = dict(doc['rx'], **{name: val})
            rx['readings'] = [dict(row, **{name: val}) for row in rx['readings']]
            self.assertTrue(check(dict(doc, rx=rx)))
        for tx in (dict(positions=8), dict(positions=24), dict(queue_api=0), dict(poll=0)):
            self.assertTrue(check(dict(doc, tx={**doc['tx'], **tx})))
        reads = doc['rx']['readings']
        for rows in (reads[:1], reads * 2):
            self.assertTrue(check(dict(doc, rx=dict(doc['rx'], readings=rows))))
        for i, row in enumerate(reads):
            for field in row:
                for value in (None, False if field == 'base_matches' else row[field] + 1):
                    altered = reads.copy()
                    altered[i] = dict(row, **{field: value})
                    self.assertTrue(check(dict(doc, rx=dict(doc['rx'], readings=altered))))
        for i, row in enumerate(doc['samples']):
            for changes in (dict(dma_matches=None), dict(fcs_in_buffer=True),
                            dict(omci_integrity=False), dict(index=2048), dict(omci_bytes=13),
                            dict(omci_bytes=1981), dict(returned=[None, *row['returned'][1:]])):
                samples = doc['samples'].copy()
                samples[i] = dict(row, **changes)
                self.assertTrue(check(dict(doc, samples=samples)))
        for changes in (dict(address=0), dict(published=['00000000']),
                        dict(returned=['8000000X'] * 3), dict(omci_bytes=True),
                        dict(index=-1), dict(fcs_in_buffer=0)):
            with self.assertRaises(ValueError):
                check(dict(doc, samples=[dict(doc['samples'][0], **changes)]))

    def test_descriptor_session(self):
        doc = self.descriptor_example()
        gpon = firmware.HERE/'gpon'
        binding = offline.parse_binding((EXAMPLES/'onu.status').read_bytes())
        for queues in (self.legacy_queue_sample(), json.loads((EXAMPLES/'queues.json').read_bytes())):
            def check(sample, pair=binding, trace=queues):
                return offline.check_descriptors(sample, doc['crc32'], pair, trace)[1]
            self.assertEqual(check(doc), [])
            for changes in (dict(epoch=3), dict(omcc_gem=426), dict(source='bench')):
                self.assertTrue(check(dict(doc, **changes)))
            self.assertTrue(check(doc, trace=dict(queues, sid_omcc=65)))
            extended = (binding[0], dict(binding[1], omci='extended'))
            self.assertTrue(check(dict(doc, extended=False, samples=doc['samples'][:2]), extended))

    def test_descriptor_control_bits_match_driver(self):
        # Compile the overlay functions with memory-only read/write primitives.
        # Each individual bit is flipped once, including unused bits ignored by RX.
        gpon = firmware.HERE/'gpon'
        dma = (gpon/'rtl9607c_dma.h').read_text()
        def fragment(start, end):
            a = dma.index(start)
            return dma[a:dma.index(end, a)]
        source = r'''
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include "rtl9607c_data.h"
typedef unsigned int u32, dma_addr_t;
#define BIT(n) (1U << (n))
#define lower_32_bits(x) (x)
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, v) ((x) = (v))
#define dma_wmb() ((void)0)
#define dma_rmb() ((void)0)
'''
        source += fragment('struct uf_gmac_rx_desc {', '/* Dedicated sideband RX')
        source += fragment('struct uf_gmac_tx_desc {', '/* Only the descriptor array')
        source += fragment('static inline bool uf_gmac_pon_tx_returned(', '/* Never skip a busy')
        source += r'''
int main(void)
{
    unsigned int rx, posted, ext, len, head, count, a, b, c, d;
    while (scanf("%u%u%u%u%u%u%x%x%x%x", &rx, &posted, &ext, &len, &head, &count,
                 &a, &b, &c, &d) == 10) {
        bool last = head == count - 1, valid;
        if (rx) {
            struct uf_gmac_rx_desc desc = {a, 0, b, c};
            struct uf_gmac_rx frame;
            if (posted) {
                uf_gmac_rx_arm(&desc, 0, 2048, last);
                valid = a == desc.opts1 && b == desc.opts2 && c == desc.opts3;
            } else {
                int raw = uf_gmac_rx_done(&frame, &desc, 0, 2046);
                valid = !!(a & BIT(30)) == last &&
                    (raw == (int)len || raw == (int)(len + UF_9607C_OMCI_EXTRA)) &&
                    !uf_gmac_mgmt_rx_size(&frame, UF_9607C_OMCI_REASON, 64, raw, ext);
            }
        } else if (posted) {
            struct uf_gmac_tx_route route;
            struct uf_gmac_tx_plan plan;
            valid = !uf_gmac_mgmt_tx(&route, 64) && route.queue == 4 &&
                !uf_gmac_tx_plan_size(&plan, &route, 64, len, head, head, count, 0, ext) &&
                plan.poll == 1 && a == (plan.opts1 | BIT(31)) && b == plan.opts2 &&
                c == plan.opts3 && d == plan.opts4;
        } else {
            struct uf_gmac_tx_desc desc = {a, 0, b, c, d};
            valid = uf_gmac_pon_tx_returned(&desc, desc.opts1, len, last, true, 64);
        }
        printf("%d\n", valid);
    }
    return 0;
}
'''
        doc = self.current_descriptors(self.descriptor_example())
        cases, expected = [], []
        for row in doc['samples']:
            direction = row['direction']
            for field in ('published', 'returned'):
                words = row[field]
                for bit in range(-1, 32 * len(words)):
                    saved = words[bit // 32]
                    if bit >= 0:
                        words[bit // 32] = f'{int(saved, 16) ^ (1 << (bit % 32)):08x}'
                    meta = [int(direction == 'rx'), int(field == 'published'), int(row['format'] == 'extended'),
                            row['omci_bytes'], row['index'], doc[direction]['positions']]
                    cases.append(' '.join([*map(str, meta), *words, *(['0'] if direction == 'rx' else [])]))
                    expected.append('0' if offline.check_descriptors(doc, doc['crc32'])[1] else '1')
                    words[bit // 32] = saved
        self.assertEqual(len(cases), 896 + 8)
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'controls'
            subprocess.run(['cc', *INCLUDES, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', gpon,
                            '-x', 'c', '-', '-o', exe], input=source, text=True, check=True)
            actual = subprocess.check_output([exe], input='\n'.join(cases), text=True).splitlines()
        self.assertEqual(actual, expected)

    @requires_ram
    def test_descriptor_cli(self):
        gpon = firmware.HERE/'gpon'
        doc = (EXAMPLES/'descriptors.json').read_bytes()
        pair = ['--olt', EXAMPLES/'olt.json', '--onu', EXAMPLES/'onu.status']
        combined = [*pair, '--queues', EXAMPLES/'queues.json', '--wan', EXAMPLES/'wan.status']
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'controls'
            cmd = ['python3', '-B', firmware.HERE/'offline.py', '--omci-descriptors', path, '--json']
            for raw, args, code in ((doc, [], 0), (doc, pair, 0), (doc, combined, 0),
                                    (doc.replace(b'30000030', b'b0000030'), combined, 1),
                                    (doc.replace(b'"epoch": 2', b'"epoch": 3'), combined, 1),
                                    (doc.replace(b'{', b'{"source":"private-record",', 1), [], 2),
                                    (doc.replace(b'{', b'{"sdu":"private-record",', 1), [], 2),
                                    (doc, ['--traffic', path], 2)):
                path.write_bytes(raw)
                res = subprocess.run([*cmd, *args], capture_output=True)
                self.assertEqual(res.returncode, code, res.stderr)
                self.assertNotIn(b'private-record', res.stdout + res.stderr)
                if code != 2:
                    result = json.loads(res.stdout)
                    self.assertFalse(result['physical_trial'])
                    self.assertEqual(bool(result['differences']), bool(code))
                    self.assertEqual(result['omci_descriptors']['binding_included'], bool(args))
                    self.assertEqual(result['omci_descriptors']['queues_included'], args == combined)
                    self.assertNotIn(b'9ca00000', res.stdout)

    def test_queue_example_matches_guest(self):
        # Extract the guest's actual declarations. Avoid duplicating the
        # accepted SID pairs or the VLAN list in the Python comparator.
        gpon = firmware.HERE/'gpon'
        example = json.loads((EXAMPLES/'queues.json').read_bytes())
        tables = (TESTS/'vm/tables.h').read_text()
        routes = tables[tables.index('#define GUEST_ROUTE'):tables.index('#undef GUEST_ROUTE')]
        source = '#include <errno.h>\n#include <stdio.h>\n#include "rtl9607c_data.h"\n' + routes + r'''
int main(void)
{
    unsigned int n = sizeof(guest_routes) / sizeof(guest_routes[0]);
    if (!uf_queue_routes_valid(guest_routes, n, 0x8001, 1, 64))
        return 1;
    for (unsigned int i = 0; i < n; i++) {
        const struct uf_service_vlans *v = &guest_routes[i].vlans;
        struct uf_queue_layout q;
        if (uf_queue_select(guest_routes, n, &guest_routes[i].layout, v, 0, 0, &q))
            return 2;
        printf("%u %u %u %u %u %u %u %u %u %u %u", q.tcont, q.ctp, q.upstream, q.downstream,
               q.us_descriptor, q.ds_descriptor, q.rx_sid, q.tx_sid, q.tcont_slot, q.traffic, v->native);
        for (unsigned int j = 0; j < v->count; j++)
            printf(" %u", v->vid[j]);
        puts("");
    }
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'routes'
            subprocess.run(['cc', *INCLUDES, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', gpon,
                            '-x', 'c', '-', '-o', exe], input=source, text=True, check=True)
            observed = subprocess.check_output([exe], text=True).splitlines()
        names = ('tcont', 'ctp', 'queue_us', 'queue_ds', 'descriptor_us', 'descriptor_ds',
                 'sid_rx', 'sid_tx', 'slot', 'traffic', 'untagged')
        self.assertEqual([list(map(int, row.split())) for row in observed],
                         [[*(int(route[k]) for k in names), *route['vlans']] for route in example['routes']])

    @staticmethod
    def legacy_queue_sample():
        sample = json.loads((EXAMPLES/'queues.json').read_bytes())
        live = sample.pop('readings')[3]
        sample.pop('offer')
        return dict(sample, format='v1',
                    reading={k: v for k, v in live.items() if k not in ('phase', 'ns', 'rx_idle', 'tx_idle')})

    def test_queue_binding(self):
        gpon = firmware.HERE/'gpon'
        sample = self.legacy_queue_sample()
        session, service = offline.parse_binding((EXAMPLES/'onu.status').read_bytes())
        def check(doc, active=service):
            return offline.check_queues(doc, sample['crc32'], session, active)
        self.assertEqual(check(sample), ({'source': 'simulation', 'routes': 3, 'route': 2}, []))
        for i, route in enumerate(sample['routes'], 1):
            row = {k: v for k, v in route.items() if k not in ('vlans', 'untagged')}
            active = dict(service, vlans=route['vlans'], untagged=route['untagged'])
            self.assertEqual(check(dict(sample, reading={**sample['reading'], **row}), active)[0]['route'], i)
        for name, value in sample['reading'].items():
            for replacement in (None, False if type(value) is bool else value + 1):
                with self.subTest(field=name, replacement=replacement):
                    record = dict(sample, reading={**sample['reading'], name: replacement})
                    summary, issues = check(record)
                    self.assertTrue(issues)
                    self.assertIsNone(summary['route'])
        for change in ({'reading': None}, {'slot_omcc': 17}, {'sid_omcc': 53}, {'sid_omcc': 88},
                       {'crc32': 'ffffffff'}, {'routes': sample['routes'] + [dict(sample['routes'][0], slot=4)]}):
            self.assertTrue(check(dict(sample, **change))[1])
        for change in ({'traffic': 4}, {'vlans': [4084]}, {'vlans': [600, 600]},
                       {'vlans': [600, 202]}, {'vlans': []}, {'tcont': 1}):
            routes = [dict(sample['routes'][0], **change), *sample['routes'][1:]]
            self.assertTrue(check(dict(sample, routes=routes))[1])
        implicit = dict(service, alloc_id=service['onu_id'])
        self.assertFalse(check(dict(sample, slot_omcc=17), implicit)[1])
        self.assertTrue(check(sample, implicit)[1])

    def test_queue_input_rejects_unknown_fields(self):
        sample = self.legacy_queue_sample()
        session, service = offline.parse_binding((EXAMPLES/'onu.status').read_bytes())
        for change in ({'reading': dict(sample['reading'], extra='data')}, {'serial': ''},
                       {'sid_omcc': True}, {'slot_omcc': 32}, {'routes': []},
                       {'reading': dict(sample['reading'], tx_active=1)},
                       {'reading': dict(sample['reading'], generation=1 << 32)},
                       {'routes': [dict(sample['routes'][0], sid_tx=128)]}):
            with self.assertRaises(ValueError):
                offline.check_queues(dict(sample, **change), sample['crc32'], session, service)

    def test_queue_cycle(self):
        gpon = firmware.HERE/'gpon'
        sample = json.loads((EXAMPLES/'queues.json').read_bytes())
        binding = offline.parse_binding((EXAMPLES/'onu.status').read_bytes())
        rows = sample['readings']

        def check(**changes):
            return offline.check_queues(dict(sample, **changes), sample['crc32'], *binding)

        self.assertEqual(check(), (dict(source='simulation', routes=3, route=2,
                                        readings=6, supervisions=1, cycle_checked=True,
                                        drain_checked=True), []))
        more = [*rows[:-1], dict(rows[4], ns=rows[4]['ns'] + 1), rows[-1]]
        self.assertEqual(check(readings=more)[0]['supervisions'], 2)
        self.assertTrue(check(readings=more)[0]['cycle_checked'])
        for bad in ([], rows[:4], rows[:-1], [*more, rows[-1]], [*more, rows[4]]):
            result, issues = check(readings=bad)
            self.assertIn('Queues · Incomplete cycle or phases out of order', issues)
            self.assertEqual(result['supervisions'], sum(row['phase'] == 'supervision' for row in bad))
        for i, row in enumerate(rows):
            for name, value in row.items():
                if name == 'phase':
                    continue
                changed = not value if type(value) is bool else value + 1
                if name == 'ns':
                    changed = rows[i-1]['ns']
                for replacement in (None, changed):
                    with self.subTest(phase=i, field=name, replacement=replacement):
                        copy = [*rows]
                        copy[i] = dict(row, **{name: replacement})
                        result, issues = check(readings=copy)
                        if name in ('rx_idle', 'tx_idle') and row['rx_active'] and replacement is not None:
                            self.assertEqual(issues, [])
                            self.assertTrue(result['drain_checked'])
                            continue
                        self.assertTrue(issues)
                        self.assertIsNone(result['route'])
                        self.assertFalse(result['cycle_checked'])
                        self.assertFalse(result['drain_checked'])
            self.assertTrue(check(readings=rows[:i] + rows[i+1:])[1])
            copy = [*rows]
            copy[i], copy[i-1] = copy[i-1], copy[i]
            self.assertTrue(check(readings=copy)[1])
            copy = [*rows]
            copy[i] = dict(row, phase='publication' if i != 3 else 'check')
            self.assertTrue(check(readings=copy)[1])

    def test_queue_drain_and_legacy_cycle(self):
        gpon = firmware.HERE/'gpon'
        doc = json.loads((EXAMPLES/'queues.json').read_bytes())
        binding = offline.parse_binding((EXAMPLES/'onu.status').read_bytes())
        def check(rows, version='v3'):
            return offline.check_queues(dict(doc, format=version, readings=rows), doc['crc32'], *binding)
        idle = ('rx_idle', 'tx_idle')
        rows = doc['readings']
        old = [{k: v for k, v in row.items() if k not in idle} for row in rows]
        result, issues = check(old, 'v2')
        self.assertEqual(issues, [])
        self.assertTrue(result['cycle_checked'])
        self.assertFalse(result['drain_checked'])
        for mixed, version in ((rows, 'v2'), (old, 'v3')):
            with self.assertRaises(ValueError):
                check(mixed, version)
        for i, row in enumerate(rows):
            for rx in (False, True):
                for tx in (False, True):
                    altered = rows.copy()
                    altered[i] = dict(row, rx_idle=rx, tx_idle=tx)
                    result, issues = check(altered)
                    allowed = row['rx_active'] or (rx and tx)
                    self.assertEqual(not issues, allowed)
                    self.assertEqual(result['drain_checked'], allowed)
            for field in idle:
                for invalid in (0, 1, 'false', []):
                    altered = rows.copy()
                    altered[i] = dict(row, **{field: invalid})
                    with self.assertRaises(ValueError):
                        check(altered)

    def test_queue_cycle_selects_from_request(self):
        gpon = firmware.HERE/'gpon'
        sample = json.loads((EXAMPLES/'queues.json').read_bytes())
        binding = offline.parse_binding((EXAMPLES/'onu.status').read_bytes())
        def check(**changes):
            return offline.check_queues(dict(sample, **changes), sample['crc32'], *binding)
        for name, value in sample['offer'].items():
            for replacement in (None, value + 1):
                with self.subTest(field=name, replacement=replacement):
                    self.assertTrue(check(offer=dict(sample['offer'], **{name: replacement}))[1])
        alternate = dict(sid_rx=57, sid_tx=88)
        rows = [dict(row, **alternate) for row in sample['readings']]
        offer = dict(sample['offer'], **alternate)
        self.assertTrue(check(readings=rows)[1])
        self.assertTrue(check(offer=offer)[1])
        self.assertEqual(check(offer=offer, readings=rows)[0]['route'], 3)
        self.assertTrue(check(slot_omcc=17)[1])
        self.assertTrue(check(routes=sample['routes'] + [dict(sample['routes'][1], slot=12)])[1])
        for change in (dict(format='v4'), dict(source='qemu'), dict(readings={}),
                       dict(offer=None), dict(offer=dict(offer, gem=True)),
                       dict(offer=dict(offer, generation=0)), dict(offer=dict(offer, slot=17)),
                       dict(readings=[dict(rows[0], phase='unknown')]),
                       dict(readings=[dict(rows[0], ns=1 << 64)]),
                       dict(readings=[dict(rows[0], ns=True)]),
                       dict(readings=[dict(rows[0], rx_active=0)])):
            with self.assertRaises(ValueError):
                check(**change)

    @requires_ram
    def test_queue_cli(self):
        gpon = firmware.HERE/'gpon'
        sample = (EXAMPLES/'queues.json').read_bytes()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'queues'
            cmd = ['python3', '-B', str(firmware.HERE/'offline.py'), '--queues', path, '--json']
            self.assertEqual(subprocess.run(cmd, capture_output=True).returncode, 2)
            cmd += ['--olt', EXAMPLES/'olt.json', '--onu', EXAMPLES/'onu.status', '--wan', EXAMPLES/'wan.status']
            for raw, code in ((sample, 0), (json.dumps(self.legacy_queue_sample()).encode(), 0),
                              (sample.replace(b'"generation": 9', b'"generation": 1'), 1),
                              (sample.replace(b'"rx_idle": true', b'"rx_idle": false', 1), 1),
                              (sample.replace(b'"tx_idle": true', b'"tx_idle": null', 1), 1),
                              (sample.replace(b'"tx_idle": true', b'"tx_idle": 1', 1), 2),
                              (sample.replace(b'"phase": "stop"', b'"phase": "reservation"'), 1),
                              (sample.replace(b'{', b'{"source":"private-record",', 1), 2)):
                path.write_bytes(raw)
                res = subprocess.run(cmd, capture_output=True)
                self.assertEqual(res.returncode, code, res.stderr)
                self.assertNotIn(b'private-record', res.stdout + res.stderr)
                if code != 2:
                    result = json.loads(res.stdout)
                    self.assertFalse(result['physical_trial'])
                    self.assertTrue(result['wan_included'])
                    self.assertEqual(bool(result['differences']), bool(code))

    def test_idle_controls_and_kernel(self):
        case = json.loads((EXAMPLES/'samples.json').read_bytes())
        def check(doc):
            return offline.idle_readings(doc, case['crc32'], case['kernel_before'])[1]
        self.assertEqual(check(case), [])
        for key, value in (('crc32', '00000000'), ('kernel_before', '0'*64),
                           ('kernel_after', None), ('same_boot', False), ('luci', None)):
            self.assertTrue(check(dict(case, **{key: value})))
        for key in case['luci']:
            panel = dict(case['luci'], **{key: 'Reading unavailable'})
            self.assertTrue(check(dict(case, luci=panel)))
        for index in range(3):
            for key, value in (('profile', 'invalid'), ('mode', '0x08'), ('rst_done', 1),
                               ('soft_rst', 1), ('clock_stop', 1), ('override125', 0),
                               ('burst_override', 0), ('profile', None)):
                rows = case['samples'].copy()
                rows[index] = dict(rows[index], **{key: value})
                self.assertTrue(check(dict(case, samples=rows)))
        for bits in range(8):
            flags = {key: bits >> i & 1 for i, key in enumerate(offline.BITS)}
            labels = ('clock stop selected', '125 MHz override', 'burst override')
            controls = ', '.join(v for i, v in enumerate(labels) if bits & (1 << i))
            panel = dict(case['luci'], controls=controls or 'No stop or override selected')
            self.assertEqual(check(dict(case, luci=panel, samples=[
                dict(row, **flags) for row in case['samples']])), [])

    def test_return_comparison(self):
        case = json.loads((EXAMPLES/'return.json').read_bytes())
        def check(doc):
            return offline.check_return(doc, case['ram']['crc32'])[1]
        self.assertFalse(check(case))
        for key in ('autostart', 'no_new_load', 'profile_preserved'):
            self.assertTrue(check(dict(case, **{key: False})))
        for phase in ('before', 'ram', 'after'):
            for key, value in (('crc32', 'ffffffff'), ('mode', 'bench'), ('profile_intact', False),
                               ('luci', None), ('port', 'lan1'), ('responses', 2), ('vlans', [202])):
                self.assertTrue(check(dict(case, **{phase: dict(case[phase], **{key: value})})))
        before = dict(case['before'], vlans=[202, 600])
        self.assertTrue(check(dict(case, before=before)))
        self.assertFalse(check(dict(case, before=before, after=dict(before, vlans=[600, 202]))))

    def test_bench_record_rejects_unknown_fields_and_wrong_types(self):
        case = json.loads((EXAMPLES/'samples.json').read_bytes())
        rows = case['samples']
        for bad in (dict(case, samples=rows[:2]), dict(case, samples=[dict(rows[0], rst_done=False)]*3),
                    dict(case, luci=dict(case['luci'], mac='')), dict(case, same_boot=1),
                    dict(case, raw=''), dict(case, kernel_after=['a'])):
            with self.assertRaises(ValueError):
                offline.idle_readings(bad, case['crc32'], case['kernel_before'])
        case = json.loads((EXAMPLES/'return.json').read_bytes())
        for key, value in (('vlans', [600, 600]), ('vlans', [4084]), ('vlans', [True]),
                           ('profile_intact', 1), ('responses', True), ('serial', '')):
            with self.assertRaises(ValueError):
                offline.check_return(dict(case, before=dict(case['before'], **{key: value})), case['ram']['crc32'])

    @requires_ram
    def test_bench_record_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'record'
            for name, source in (('samples', 'samples'), ('bench-return', 'return')):
                example = (EXAMPLES/f'{source}.json').read_bytes()
                cmd = ['python3', '-B', str(firmware.HERE/'offline.py'), '--'+name, str(path), '--json']
                for raw, status in ((example, 0), (example.replace(b'true', b'null', 1), 1),
                                    (example.replace(b'{', b'{"source":"private-input",', 1), 2)):
                    path.write_bytes(raw)
                    res = subprocess.run(cmd, capture_output=True)
                    self.assertEqual(res.returncode, status, res.stderr)
                    self.assertNotIn(b'private-input', res.stdout+res.stderr)
                    if status != 2:
                        self.assertFalse(json.loads(res.stdout)['physical_trial'])

    def test_optical_measurements(self):
        case = json.loads((EXAMPLES/'measurements.json').read_bytes())
        crc = case['crc32']
        info, issues = offline.check_measurements(case, crc)
        self.assertEqual(info, {'source': 'simulation', 'rx_error_max_db': '0.3', 'tx_error_max_db': '0.2'})
        self.assertEqual(issues, [])
        for field, value in (('crc32', '00000000'), ('attenuation_db', None),
                             ('los', [False, False, False]), ('los', [None, True, False]),
                             ('burst_meter', False), ('burst_meter', None)):
            self.assertTrue(offline.check_measurements(dict(case, **{field: value}), crc)[1])
        for key in ('rx', 'tx'):
            for field in case[key]:
                modified = dict(case, **{key: dict(case[key], **{field: None})})
                self.assertTrue(offline.check_measurements(modified, crc)[1])

    def test_optical_limits(self):
        case = json.loads((EXAMPLES/'measurements.json').read_bytes())
        for side, reference, ok in (('rx', '-27.9', True), ('rx', '-27.901', False),
                                    ('rx', '-8.101', True), ('rx', '-8.100', False),
                                    ('tx', '1.6', True), ('tx', '1.599', False),
                                    ('tx', '4.9', True), ('tx', '4.901', False)):
            report = dict(case)
            report[side] = dict(case[side], reference_dbm=reference, uncertainty_db='0.1',
                                onu_dbm=reference, tolerance_db='0.1')
            with self.subTest(side=side, reference=reference):
                self.assertEqual(not offline.check_measurements(report, case['crc32'])[1], ok)
        case['rx']['tolerance_db'] = '0.299'
        self.assertIn('Deviation', offline.check_measurements(case, case['crc32'])[1][0])
        case['rx'].update(reference_dbm='-8', onu_dbm=None)
        self.assertEqual(len(offline.check_measurements(case, case['crc32'])[1]), 2)

    def test_optical_malformed(self):
        case = json.loads((EXAMPLES/'measurements.json').read_bytes())
        for change in ({'source': 'undefined'}, {'attenuation_db': '-1'}, {'los': [0, 1, 0]},
                       {'burst_meter': 1}, {'los': [False]}, {'crc32': 'unexpected'},
                       {'tx': dict(case['tx'], secret='private')}, {'meter': 'id'}):
            with self.assertRaises(ValueError):
                offline.check_measurements(dict(case, **change), case['crc32'])
        for value in (True, -1, 'NaN', '0E2', '1.0000', '2,5', ' 0.5', '-0.1', ''):
            with self.assertRaises(ValueError):
                offline.check_measurements(dict(case, rx=dict(case['rx'], uncertainty_db=value)), case['crc32'])

    @requires_ram
    def test_optical_cli(self):
        case = (EXAMPLES/'measurements.json').read_bytes()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'optical'
            cmd = ['python3', '-B', str(firmware.HERE/'offline.py'), '--measurements', str(path), '--json']
            for raw, code in ((case, 0), (case.replace(b'-19.4', b'-8.1'), 1),
                              (case.replace(b'{', b'{"crc32":"11111111",', 1), 2)):
                path.write_bytes(raw)
                r = subprocess.run(cmd, capture_output=True)
                self.assertEqual(r.returncode, code, r.stderr)
                if code != 2:
                    result = json.loads(r.stdout)
                    self.assertEqual(result['measurements']['source'], 'simulation')
                    self.assertFalse(result['physical_trial'])
                    self.assertEqual(bool(result['differences']), bool(code))

    def test_omci_matrix_matches_driver(self):
        import omci_profile
        # Derive the class set and attribute widths directly from the same
        # handler built into the kernel, including any newly added classes.
        source = r'''
#include <stdio.h>
#include "rtl9607c_channel.h"
int main(void)
{
    struct uf_mib_profile p = { .present = 1 }, none = {0};
    struct uf_path path = {0};
    struct uf_onu_serial sn = {0};
    unsigned char dst[32];
    unsigned int id, bit;

    for (id = 0; id <= 65535; id++) {
        unsigned int full = uf_mib_mask(&p, id), base = uf_mib_mask(&none, id);
        if (!full && !base)
            continue;
        printf("%u %u %u", id, base, full);
        for (bit = 0x8000; bit; bit >>= 1)
            printf(" %u", uf_mib_values(&p, &sn, 0, &path, 0, id, 0, bit, dst));
        puts("");
    }
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'matrix'
            subprocess.run(['cc', *INCLUDES, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', firmware.HERE/'gpon',
                            '-x', 'c', '-', '-o', exe], input=source, text=True, check=True)
            rows = subprocess.check_output([exe], text=True).splitlines()
        matrix = {}
        for row in rows:
            key, *attrs = map(int, row.split())
            matrix[key] = attrs
        expected = {key: [minimal, omci_profile.readable_mask(key, True),
                          *widths, *([0] * (16 - len(widths)))]
                    for key, (minimal, _, widths) in omci_profile.CLASSES.items()}
        self.assertEqual(matrix, expected)

    def test_omci_profile(self):
        p = json.loads((EXAMPLES/'omci-profile.json').read_bytes())
        self.assertEqual(offline.check_profile(p), ({'inventory': 'extended', 'requests': 13}, []))
        rows = p['requests']
        for idx, changes, expected in (
                (0, {'class': 256}, 'require class 2'),
                (2, {'class': 999}, 'Class not implemented'),
                (3, {'instance': 2}, 'Instance outside the profile'),
                (4, {'operation': 'set'}, 'Attributes do not match'),
                (5, {'format': 'basic'}, 'exceeds 25'),
                (6, {'mask': 'ffff'}, '20ff'),
                (8, {'mask': 'c000'}, '4000'),
                (9, {'instance': p['ctp'] + 1}, 'Instance outside the profile'),
                (10, {'class': 7}, 'Operation unavailable')):
            _, errors = offline.check_profile(dict(p, requests=[dict(rows[idx], **changes)]))
            self.assertIn(expected, ' '.join(errors))
        self.assertIn('requires GEM', offline.check_profile(dict(p, ctp=None))[1][0])
        self.assertIn('Extended format unavailable', ' '.join(offline.check_profile(dict(p, inventory='basic'))[1]))
        minimal = dict(p, inventory='missing')
        self.assertIn('Board inventory required', ' '.join(offline.check_profile(minimal)[1]))
        request = dict(rows[5], format='basic', mask='a000')
        self.assertFalse(offline.check_profile(dict(minimal, requests=[request]))[1])
        self.assertTrue(offline.check_profile(dict(minimal, requests=[dict(request, mask='4000')]))[1])

    def test_omci_sequence_inventory(self):
        profile = json.loads((EXAMPLES/'omci-sequence.json').read_bytes())
        result, issues = offline.check_sequence(profile)
        self.assertFalse(issues)
        self.assertEqual(result['requests'], 42)
        self.assertEqual([(r['lines'], r['read_count']) for r in result['mib_readings']], [(10, 10), (11, 11)])
        self.assertEqual(result['sequence'][20]['dynamic_classes'], [266, 268, 272])
        self.assertEqual(result['sequence'][-1]['dynamic_classes'], [])
        upload, first = profile['requests'][:2]
        minimal = dict(profile, inventory='missing', ctp=None, gal=None, iw=None, requests=[upload, first])
        result, issues = offline.check_sequence(minimal)
        self.assertFalse(issues)
        self.assertEqual(result['mib_readings'], [dict(format='basic', request=1, lines=4, read_count=1)])

    def test_omci_sequence_rejected_changes_do_not_commit(self):
        profile = json.loads((EXAMPLES/'omci-profile.json').read_bytes())
        ctp, gal, iw, get = profile['requests'][-4:]
        delete = dict(ctp, operation='delete')
        rows = [iw, get, ctp, gal, iw, ctp, delete, get]
        result, issues = offline.check_sequence(dict(profile, requests=rows))
        self.assertEqual(len(issues), 4)
        self.assertEqual([r['request'] for r in result['sequence'] if not r['consistent']], [1, 2, 6, 7])
        self.assertEqual(result['sequence'][0]['dynamic_classes'], [])
        self.assertEqual(result['sequence'][-1]['dynamic_classes'], [266, 268, 272])
        invalid = dict(get, mask='ffff')
        result, issues = offline.check_sequence(dict(profile, requests=[ctp, invalid]))
        self.assertTrue(issues)
        self.assertEqual(result['sequence'], [])

    def test_omci_sequence_snapshot(self):
        profile = json.loads((EXAMPLES/'omci-profile.json').read_bytes())
        start, read = profile['requests'][:2]
        ctp = profile['requests'][-4]
        rows = [ctp, start, dict(ctp, operation='delete'), dict(read, format='extended'),
                *([read] * 5), dict(start, operation='mib_reset'), read]
        result, issues = offline.check_sequence(dict(profile, requests=rows))
        self.assertEqual(len(issues), 2)
        self.assertEqual(result['sequence'][8]['line'],
                         {'class': 268, 'instance': 325, 'mask': 'fa80', 'index': 4})
        self.assertEqual(result['mib_readings'][0]['read_count'], 5)

    @requires_ram
    def test_omci_sequence_cli(self):
        profile = json.loads((EXAMPLES/'omci-sequence.json').read_bytes())
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'profile'
            cmd = ['python3', '-B', firmware.HERE/'offline.py', '--omci-sequence', path, '--json']
            for data, options, code in ((profile, [], 0),
                                        (dict(profile, requests=profile['requests'][1:]), [], 1),
                                        (dict(profile, unexpected='PRIVATE_VALUE'), [], 2),
                                        (profile, ['--omci-profile', path], 2)):
                path.write_text(json.dumps(data))
                run = subprocess.run([*cmd, *options], capture_output=True)
                self.assertEqual(run.returncode, code, run.stderr)
                self.assertNotIn(b'PRIVATE_VALUE', run.stdout + run.stderr)
                if code != 2:
                    output = json.loads(run.stdout)
                    self.assertFalse(output['physical_trial'])
                    self.assertEqual(len(output['omci_profile']['sequence']), len(data['requests']))
                    self.assertEqual(bool(output['differences']), bool(code))

    def test_omci_malformed(self):
        p = json.loads((EXAMPLES/'omci-profile.json').read_bytes())
        row = p['requests'][2]
        for change in ({'class': True}, {'instance': 65536}, {'mask': '0x80'},
                       {'mask': '0000'}, {'mask': 16384}, {'operation': 'delete'},
                       {'operation': 'other'}, {'format': 10}, {'payload': 'private'}):
            with self.assertRaises(ValueError):
                offline.check_profile(dict(p, requests=[dict(row, **change)]))
        for change in ({'requests': []}, {'inventory': 1}, {'omci_profile': 'v2'}, {'tcont': False},
                       {'gal': 0}, {'ctp': -1}, {'iw': 0}, {'secret': 'private'}):
            with self.assertRaises(ValueError):
                offline.check_profile(dict(p, **change))

    @requires_ram
    def test_omci_cli(self):
        data = (EXAMPLES/'omci-profile.json').read_bytes()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'profile'
            cmd = ['python3', '-B', str(firmware.HERE/'offline.py'), '--omci-profile', str(path), '--json']
            for raw, code in ((data, 0), (data.replace(b'extended', b'basic', 1), 1),
                              (data.replace(b'{', b'{"gal":6,', 1), 2),
                              (data.replace(b'{', b'{"secret":"private",', 1), 2)):
                path.write_bytes(raw)
                r = subprocess.run(cmd, capture_output=True)
                self.assertEqual(r.returncode, code, r.stderr)
                self.assertNotIn(b'private', r.stdout + r.stderr)
                if code != 2:
                    result = json.loads(r.stdout)
                    self.assertFalse(result['physical_trial'])
                    self.assertEqual(bool(result['differences']), bool(code))
            for other in ('--olt', '--recovery', '--compare', '--wan'):
                r = subprocess.run(cmd + [other, str(path)], capture_output=True)
                self.assertEqual(r.returncode, 2)
                self.assertIn(b'usage:', r.stderr)

    def setUp(self):
        self.example = (EXAMPLES/'service.json').read_bytes()
        self.pair = json.loads(self.example)
        self.olt = (EXAMPLES/'olt.json').read_bytes()
        self.onu = (EXAMPLES/'onu.status').read_bytes()
        self.wan = (EXAMPLES/'wan.status').read_bytes()
        self.recovery = (EXAMPLES/'recovery.json').read_bytes()

    def test_recovery(self):
        for cause, label in offline.CAUSES.items():
            raw = self.recovery.replace(b'signal', cause.encode())
            trial = json.loads(raw)
            summary, errors = offline.compare_recovery(raw, trial['crc32'])
            self.assertEqual(errors, [])
            self.assertEqual(summary['reason'], label)
            self.assertEqual(summary['before'], dict(epoch=2, revision=4, generation=9))
            self.assertEqual(summary['after'], dict(epoch=3, revision=4, generation=10))
            # A revision can restart at a smaller value after a new activation.
            trial['after']['onu'] = trial['after']['onu'].replace('revision=4', 'revision=1')
            self.assertFalse(offline.compare_recovery(json.dumps(trial), trial['crc32'])[1])

    def test_management_recovery(self):
        trial = json.loads(self.recovery)
        counts = offline.compare_recovery(self.recovery, trial['crc32'])[0]['management']
        self.assertEqual(counts['until_failure'], dict(rx=0, tx=0))
        self.assertEqual(counts['resumption'], dict(rx=5, tx=5))
        self.assertFalse(any(counts['events'].values()))
        # A physical record has its own traffic pattern. Polled GTC events
        # need not imply either a DMA recovery or an IRQ fault.
        trial['after']['dma'] = trial['after']['dma'].replace('recovered=0', 'recovered=2')
        summary, issues = offline.compare_recovery(json.dumps(trial), trial['crc32'])
        self.assertFalse(issues)
        self.assertEqual(summary['management']['events']['recovered'], 2)
        self.assertFalse(summary['management']['events']['irq_faults'])

    def test_saturated_management_counters(self):
        for group in ('dma', 'gtc'):
            for key in offline.COUNTERS[group]:
                trial = json.loads(self.recovery)
                row = trial['after']
                row[group] = ' '.join(f'{key}=4294967295' if t.startswith(key + '=') else t
                                      for t in row[group].split())
                issues = offline.compare_recovery(json.dumps(trial), trial['crc32'])[1]
                self.assertIn(f'Counter saturated in {group}.{key}', issues)
        trial = json.loads(self.recovery)
        trial['before']['guard'] = 'guard=running last=signal phase=5 trips=4294967294'
        for phase in ('during', 'after'):
            trial[phase]['guard'] = trial[phase]['guard'].replace('trips=1', 'trips=4294967295')
        self.assertIn('Protection counter saturated',
                      offline.compare_recovery(json.dumps(trial), trial['crc32'])[1])

    def test_recovery_data_versions(self):
        trial = json.loads(self.recovery)
        summary, errors = offline.compare_recovery(self.recovery, trial['crc32'])
        self.assertEqual(summary['pending_at_failure'], 1)
        self.assertFalse(errors)
        self.assertEqual(summary['discards_without_service'], 1)
        for phase in offline.PHASES:
            trial[phase].pop('ingress')
            with self.assertRaises(ValueError):
                offline.compare_recovery(json.dumps(trial), trial['crc32'])
        trial['recovery'] = 'v2'
        summary, errors = offline.compare_recovery(json.dumps(trial), trial['crc32'])
        self.assertNotIn('discards_without_service', summary)
        self.assertEqual(summary['pending_at_failure'], 1)
        self.assertFalse(errors)
        for phase in offline.PHASES:
            trial[phase].pop('data')
            with self.assertRaises(ValueError):
                offline.compare_recovery(json.dumps(trial), trial['crc32'])
        trial['recovery'] = 'v1'
        summary, errors = offline.compare_recovery(json.dumps(trial), trial['crc32'])
        self.assertNotIn('pending_at_failure', summary)
        self.assertFalse(errors)
        for old, new in [(b'"v3"', b'"v1"'), (b'"v3"', b'"v2"'), (b'"v3"', b'"v4"'),
                         (b'"v3"', b'[]'), (b'data=v1', b'data=v2'),
                         (b'ingress=v1', b'ingress=v2'), (b'accepted=15', b'accepted=015'),
                         (b'inactive=1', b'inactive=4294967296'), (b'rejected=3', b'stale=3'),
                         (b'posted=19', b'posted=019'), (b'faults=0', b'faults=4294967296'),
                         (b'pending=1', b'pending=2048'), (b'busy=0', b'busy=0 EXAMPLE'),
                         (b'completed=19', b'posted=19')]:
            with self.subTest(new=new), self.assertRaises(ValueError):
                offline.compare_recovery(self.recovery.replace(old, new), trial['crc32'])

    def test_recovery_wan(self):
        raw = (EXAMPLES/'recovery-wan.json').read_bytes()
        crc = json.loads(raw)['crc32']
        summary, errors = offline.compare_recovery(raw, crc)
        self.assertFalse(errors)
        self.assertEqual(summary['ipv4_during_failure'], 1)
        # A client can have removed the entire lease before the outage sample.
        clean = raw.replace(b'ipv4=1 stale=1', b'ipv4=0 stale=0')
        summary, errors = offline.compare_recovery(clean, crc)
        self.assertFalse(errors)
        self.assertEqual(summary['ipv4_during_failure'], 0)
        for phase, field, old, new, issue in (
                ('before', 'wan', 'generation=9', 'generation=10', 'generation'),
                ('before', 'wan', 'carrier=1', 'carrier=0', 'inactive'),
                ('during', 'wan', 'generation=0', 'generation=9', 'still active'),
                ('during', 'wan', 'stale=1', 'stale=0', 'Leftover'),
                ('during', 'wan', 'ipv4=1', 'ipv4=2', 'Leftover'),
                ('after', 'wan', 'generation=10', 'generation=9', 'pause'),
                ('after', 'wan', 'ipv4=0', 'ipv4=1', 'pause'),
                ('after', 'wan', 'up=0', 'up=1', 'pause'),
                ('after', 'wan_active', 'generation=10', 'generation=9', 'generation'),
                ('after', 'wan_active', 'ipv4=1', 'ipv4=0', 'without an IPv4 address'),
                ('after', 'wan_active', 'ifindex=6', 'ifindex=8', 'changed')):
            with self.subTest(phase=phase, change=new):
                trial = json.loads(raw)
                trial[phase][field] = trial[phase][field].replace(old, new)
                issues = offline.compare_recovery(json.dumps(trial), crc)[1]
                self.assertTrue(any(issue in s for s in issues), issues)

    def test_recovery_wan_schema(self):
        raw = (EXAMPLES/'recovery-wan.json').read_bytes()
        crc = json.loads(raw)['crc32']
        for bad in (raw.replace(b'"v4"', b'"v3"'), raw.replace(b'"wan_active"', b'"wan"'),
                    raw.replace(b'wan=v2', b'wan=v1').replace(b' stale=1"', b'"').replace(b' stale=0"', b'"'),
                    raw.replace(b'ifindex=6', b'ifindex=06'), raw.replace(b'stale=0"', b'stale=0 EXTRA"')):
            with self.assertRaises(ValueError):
                offline.compare_recovery(bad, crc)
        for phase in offline.PHASES:
            trial = json.loads(raw)
            del trial[phase]['wan']
            with self.assertRaises(ValueError):
                offline.compare_recovery(json.dumps(trial), crc)

    def test_recovery_ingress(self):
        for phase, old, new, label in [
                ('after', 'accepted=16', 'accepted=17', 'RX activity'),
                ('before', 'stale=2', 'stale=3', 'backwards in ingress.stale'),
                ('after', 'inactive=1', 'inactive=0', 'backwards in ingress.inactive'),
                ('after', 'rejected=3', 'rejected=4294967295', 'saturated')]:
            trial = json.loads(self.recovery)
            trial[phase]['ingress'] = trial[phase]['ingress'].replace(old, new)
            with self.subTest(phase=phase, change=new):
                errors = offline.compare_recovery(json.dumps(trial), trial['crc32'])[1]
                self.assertTrue(any(label in e for e in errors), errors)
        # A quiet outage can have zero arrivals. OMCI stale counters
        # must be checked independently of their Ethernet counterparts.
        trial = json.loads(self.recovery)
        for phase in ('during', 'after'):
            trial[phase]['ingress'] = trial['before']['ingress']
        summary, errors = offline.compare_recovery(json.dumps(trial), trial['crc32'])
        self.assertFalse(errors)
        self.assertEqual(summary['discards_without_service'], 0)
        trial['before']['dma'] = trial['before']['dma'].replace('stale=0', 'stale=3')
        self.assertIn('Counter went backwards in stale',
                      offline.compare_recovery(json.dumps(trial), trial['crc32'])[1])

    def test_recovery_data_accounting(self):
        for phase, old, new, label in [
                ('after', 'completed=19 discarded=1', 'completed=20 discarded=0', 'TX activity'),
                ('after', 'discarded=1 pending=0', 'discarded=0 pending=1', 'without a confirmed discard'),
                ('after', 'faults=0', 'faults=2', 'DMA failure'),
                ('before', 'busy=0', 'busy=1', 'backwards in busy'),
                ('during', 'posted=20', 'posted=19', 'Inconsistent PON descriptor balance'),
                ('after', 'busy=0', 'busy=4294967295', 'saturated')]:
            trial = json.loads(self.recovery)
            trial[phase]['data'] = trial[phase]['data'].replace(old, new)
            with self.subTest(phase=phase, change=new):
                errors = offline.compare_recovery(json.dumps(trial), trial['crc32'])[1]
                self.assertTrue(any(label in e for e in errors), errors)
        # A fully drained queue before the outage also permits a fresh grant.
        trial = json.loads(self.recovery)
        for phase in ('during', 'after'):
            trial[phase]['data'] = trial['before']['data']
        summary, errors = offline.compare_recovery(json.dumps(trial), trial['crc32'])
        self.assertEqual(summary['pending_at_failure'], 0)
        self.assertFalse(errors)

    def test_recovery_inconsistent(self):
        for phase, field, old, new, label in (
                ('after', 'onu', 'epoch=3', 'epoch=2', 'epoch'),
                ('after', 'onu', 'generation=10', 'generation=8', 'generation'),
                ('after', 'onu', 'encrypted=0', 'encrypted=?', 'not confirmed'),
                ('before', 'onu', 'queue_ds=35', 'queue_ds=36', 'Before · Mismatch in queue_ds'),
                ('during', 'onu', 'binding=unavailable', self.onu.decode().strip(), 'still active'),
                ('after', 'guard', 'last=signal', 'last=supply', 'Protection'),
                ('during', 'guard', 'phase=5', 'phase=2', 'Protection'),
                ('during', 'guard', 'idle', 'blocked', 'Protection'),
                ('after', 'guard', 'trips=1', 'trips=2', 'Protection'),
                ('after', 'gtc', 'o5=2', 'o5=1', 'O5 history'),
                ('before', 'gtc', 'polled=0', 'polled=1', 'backwards'),
                ('before', 'dma', 'stale=0', 'stale=1', 'backwards'),
                ('after', 'dma', 'rx=13', 'rx=8', 'RX and TX'),
                ('after', 'dma', 'tx=13', 'tx=8', 'RX and TX')):
            trial = json.loads(self.recovery)
            trial[phase][field] = trial[phase][field].replace(old, new)
            with self.subTest(phase=phase, field=field, change=new):
                findings = offline.compare_recovery(json.dumps(trial), trial['crc32'])[1]
                self.assertTrue(any(label in finding for finding in findings), findings)
        self.assertIn('CRC32', offline.compare_recovery(self.recovery, 'ffffffff')[1][0])

    def test_recovery_rejects_partial_and_private_data(self):
        for old, new in ((b'phase=0', b'phase=1'), (b'trips=1', b'trips=01'),
                         (b'last=signal', b'last=unknown'), (b'o5=1', b'o5=4294967296'),
                         (b'rx=8 tx=8', b'rx=8 rx=8'), (b'v1 o5=', b'v2 o5='),
                         (b'guard=idle', b'guard=idle\n'), (b'"dma":', b'"password": "EXAMPLE", "dma":'),
                         (b'"before":', b'"before": {}, "before":'), (b'"during":', b'"loss":'),
                         (b'"reason": "signal"', b'"reason": []'),
                         (b'guard=running', b'guard=running serial=EXAMPLE')):
            raw = self.recovery.replace(old, new)
            self.assertNotEqual(self.recovery, raw)
            with self.subTest(new=new), self.assertRaises(ValueError):
                offline.compare_recovery(raw, 'ffffffff')

    @requires_ram
    def test_recovery_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            sample = Path(tmp)/'trial.json'
            command = ['python3', '-B', str(firmware.HERE/'offline.py'), '--json', '--recovery', str(sample)]
            trial = json.loads(self.recovery)
            trial['crc32'] = offline.report()['crc32']
            raw = json.dumps(trial).encode()
            for args, body, code in [([], raw, 0), ([], raw.replace(b'epoch=3', b'epoch=1'), 1),
                                     ([], raw.replace(b'idle', b'EXAMPLE'), 2),
                                     (['--compare', str(sample)], raw, 2),
                                     (['--olt', str(sample), '--onu', str(sample)], raw, 2)]:
                sample.write_bytes(body)
                result = subprocess.run(command + args, capture_output=True)
                self.assertEqual(result.returncode, code)
                for private in (b'EXAMPLE', b'32770', b'onu_id', b'binding=v1'):
                    self.assertNotIn(private, result.stdout + result.stderr)
                if code != 2:
                    report = json.loads(result.stdout)
                    self.assertFalse(report['physical_trial'])
                    self.assertEqual(report['recovery']['reason'], 'signal')
                    self.assertEqual(len(report['differences']), code)

    def test_binding_limits(self):
        session, errors = offline.compare_capture(self.olt, self.onu)
        self.assertEqual(session, dict(epoch=2, revision=4, generation=9))
        self.assertEqual(errors, [])
        record = self.onu.replace(b'epoch=2', b'epoch=18446744073709551615')
        record = record.replace(b'revision=4', b'revision=4294967295').replace(b'basic', b'extended')
        record = record.replace(b'202,303,600,4083', b'-').replace(b'encrypted=0', b'encrypted=1')
        expected = dict(json.loads(self.olt), omci='extended', encrypted=True, vlans=[])
        self.assertEqual(offline.compare_capture(json.dumps(expected), record.strip()+b'\r\n')[1], [])

    def test_wan_capture(self):
        def issues(record):
            return offline.compare_capture(self.olt, self.onu, record)[1]

        self.assertEqual(issues(self.wan.rstrip()+b'\r\n'), [])
        inactive = self.wan.replace(b'up=1 carrier=1', b'up=0 carrier=0')
        legacy = self.wan.replace(b'v2', b'v1').replace(b' stale=0', b'')
        self.assertEqual(issues(legacy), [])
        self.assertIsNone(offline.parse_wan(legacy)['stale'])
        blocked = inactive.replace(b'stale=0', b'stale=1')
        self.assertEqual(issues(blocked), ['Reopening blocked · IPv4 from the previous session'])
        for bad in (self.wan.replace(b' stale=0', b''), blocked.replace(b'ipv4=1', b'ipv4=0')):
            with self.assertRaises(ValueError):
                issues(bad)
        self.assertEqual(issues(inactive), ['IPv4 kept while the VLAN is inactive'])
        self.assertEqual(issues(inactive.replace(b'ipv4=1', b'ipv4=0')), ['VLAN 600 inactive'])
        self.assertEqual(issues(self.wan.replace(b'ipv4=1', b'ipv4=0')), ['VLAN 600 without an IPv4 address'])
        self.assertEqual(issues(self.wan.replace(b'generation=9', b'generation=10')),
                         ['WAN generation differs from the ONU binding'])
        self.assertIn('VLAN 600 authorization does not match', issues(self.wan.replace(b'allowed=1', b'allowed=0')))
        absent = inactive.replace(b'ipv4=1', b'ipv4=0').replace(b'ifindex=7', b'ifindex=0')
        self.assertEqual(issues(absent), ['VLAN 600 interface missing'])
        for old, new in [(b'v2', b'v1'), (b'v2', b'v3'), (b'600', b'601'), (b'stale=0', b'stale=1'),
                         (b'stale=0', b'stale=2'), (b'up=1', b'up=0'), (b'allowed=1', b'allowed=2'),
                         (b'ipv4=1', b'ipv4=01'), (b'ipv4=1', b'ipv4=4294967296'), (b'ifindex=7', b'ifindex=0'),
                         (b'ifindex=7', b'ifindex=2147483648'), (b'generation=9', b'generation=0')]:
            with self.subTest(new=new), self.assertRaises(ValueError):
                issues(self.wan.replace(old, new))
        for bad in (b'', self.wan * 2, self.wan + b' secret=EXAMPLE', b'\xff'):
            with self.assertRaises(ValueError):
                issues(bad)

    @requires_ram
    def test_wan_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            wan = Path(tmp)/'wan.txt'
            base = firmware.HERE/'gpon'
            cmd = ['python3', '-B', str(firmware.HERE/'offline.py'), '--json', '--wan', str(wan)]
            pair = ['--olt', str(EXAMPLES/'olt.json'), '--onu', str(EXAMPLES/'onu.status')]
            for args, data, code in (([], self.wan, 2), (pair, self.wan, 0),
                                     (pair, self.wan.replace(b'ipv4=1', b'ipv4=0'), 1),
                                     (pair, self.wan + b'secret=EXAMPLE', 2)):
                wan.write_bytes(data)
                result = subprocess.run(cmd + args, capture_output=True)
                self.assertEqual(result.returncode, code)
                for private in (b'EXAMPLE', b'ifindex=', b'32770'):
                    self.assertNotIn(private, result.stdout + result.stderr)
                if code != 2:
                    report = json.loads(result.stdout)
                    self.assertTrue(report['wan_included'])
                    self.assertFalse(report['physical_trial'])
                    self.assertEqual(len(report['differences']), code)

    def test_unknown_encryption(self):
        capture = self.onu.replace(b'encrypted=0', b'encrypted=?')
        for state in (False, True):
            expected = dict(json.loads(self.olt), encrypted=state, queue_ds=65)
            errors = offline.compare_capture(json.dumps(expected), capture)[1]
            self.assertEqual(errors, ['ONU encryption not confirmed', 'Mismatch in queue_ds'])
        with self.assertRaises(ValueError):
            offline.compare_capture(self.olt.replace(b'false', b'null'), capture)

    def test_malformed_capture(self):
        for old, new in [(b'v1', b'v2'), (b'epoch=2', b'epoch=18446744073709551616'),
                         (b'revision=4', b'revision=0'), (b'generation=9', b'generation=4294967296'),
                         (b'gem=1724', b'gem=01724'), (b'gem=1724', b'gem=1724 gem=1724'),
                         (b'state=5', b'state=4'), (b'untagged=1', b'untagged=2'),
                         (b'202,303', b'303,202'), (b'202,303', b'303,303'),
                         (b'600', b'+600'), (b'basic', b'basic\x00')]:
            with self.subTest(new=new), self.assertRaises(ValueError):
                offline.parse_binding(self.onu.replace(old, new))
        for record in (b'binding=unavailable', self.onu * 2, self.onu + b' serial=EXAMPLE', b'\xff'):
            with self.assertRaises(ValueError):
                offline.parse_binding(record)

    @requires_ram
    def test_capture_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            olt, onu = Path(tmp)/'olt.json', Path(tmp)/'onu.txt'
            olt.write_bytes(self.olt)
            cmd = ['python3', '-B', str(firmware.HERE/'offline.py'), '--json', '--olt', str(olt)]
            for args, data, code in [([], self.onu, 2), (['--onu', str(onu)], self.onu, 0),
                    (['--onu', str(onu)], self.onu.replace(b'encrypted=0', b'encrypted=?'), 1),
                    (['--onu', str(onu)], self.onu + b'serial=EXAMPLE', 2),
                    (['--onu', str(onu)], b'X' * 65537, 2),
                    (['--onu', tmp], self.onu, 2), (['--onu', str(onu), '--compare', str(olt)], self.onu, 2)]:
                onu.write_bytes(data)
                result = subprocess.run(cmd + args, capture_output=True)
                self.assertEqual(result.returncode, code)
                self.assertNotIn(b'EXAMPLE', result.stdout + result.stderr)
                if code != 2:
                    report = json.loads(result.stdout)
                    self.assertFalse(report['physical_trial'])
                    self.assertEqual(report['session']['generation'], 9)
                    self.assertEqual(len(report['differences']), code)
                    self.assertNotIn(b'32770', result.stdout)

    def test_matching_records(self):
        self.assertEqual(offline.compare(self.example), [])
        for record in self.pair.values():
            record.update(omci='basic', untagged=False, vlans=list(range(4067, 4084)))
        self.assertEqual(offline.compare(json.dumps(self.pair)), [])
        for record in self.pair.values():
            record.update(untagged=True, vlans=[], alloc_id=record['onu_id'])
        self.assertEqual(offline.compare(json.dumps(self.pair)), [])

    def test_partial_differences(self):
        self.pair['onu'].update(state=4, omci='basic', queue_us=14, encrypted=True, vlans=[600])
        issues = offline.compare(json.dumps(self.pair))
        self.assertIn('ONU outside O5', issues)
        for name in ('state', 'omci', 'queue_us', 'encrypted', 'vlans'):
            self.assertIn('Mismatch in '+name, issues)
        self.assertNotIn('32770', str(issues))

    def test_invalid_on_both_sides(self):
        for change in (dict(state=4), dict(alloc_id=41), dict(omcc_gem=1724), dict(vlans=[4084]),
                       dict(untagged=False, vlans=[]), dict(vlans=list(range(1,19)))):
            pair = json.loads(self.example)
            for record in pair.values():
                record.update(change)
            self.assertEqual(len(offline.compare(json.dumps(pair))), 2)

    def test_reject_sensitive_or_ambiguous_input(self):
        for change in (dict(password='EXAMPLE'), dict(serial='EXAMPLE'), dict(vlans=[1,1]),
                       dict(state=True), dict(gem=4096), dict(untagged=0), dict(queue_ds=None)):
            pair = json.loads(self.example)
            pair['olt'].update(change)
            with self.assertRaises(ValueError):
                offline.compare(json.dumps(pair))
        with self.assertRaises(ValueError):
            offline.compare(self.example.replace(b'"olt":', b'"olt": {}, "olt":'))


@requires_dtb
class TreeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tree = firmware.TREE.read_bytes()

    def extra(self, *props, suffix=b''):
        """Insert properties under /chosen, keeping the string offsets valid."""
        raw = self.tree
        header = list(struct.unpack_from('>10I', raw))
        offset = raw.index(b'\0\0\0\1chosen\0\0') + 12
        strings = bytearray(raw[header[3]:])
        records = bytearray()
        for key, value in props:
            records.extend(struct.pack('>III', 3, len(value), len(strings)) + value + bytes(-len(value) % 4))
            strings.extend(key + b'\0')
        body = raw[40:offset] + records + raw[offset:header[3]] + suffix
        header[1] = 40 + len(body) + len(strings)
        header[3] = 40 + len(body)
        header[8] = len(strings)
        header[9] += len(records) + len(suffix)
        return struct.pack('>10I', *header) + body + strings

    def test_reference_and_initrd_range(self):
        original, issues = verify.compare_fdt(self.tree, self.tree)
        self.assertFalse(issues)
        self.assertEqual(original, dict(nodes=64, properties=323, initrd_properties=0, identical_bytes=True))
        start, end = (name.encode() for name in verify.INITRD)
        lo, hi = struct.pack('>I', 256), struct.pack('>I', 512)
        copy = self.extra((end, hi), (start, lo))
        result, issues = verify.compare_fdt(self.tree, copy)
        self.assertFalse(issues)
        self.assertEqual(result, dict(nodes=64, properties=325, initrd_properties=2, identical_bytes=False))
        for props in ([(start, lo)], [(end, hi)], [(start, hi), (end, lo)],
                      [(start, lo), (end, hi * 2)], [(start, lo), (end, hi), (b'NEW', b'')]):
            self.assertTrue(verify.compare_fdt(self.tree, self.extra(*props))[1])

    def test_all_properties_and_unknown_fields(self):
        nodes = verify.read_tree(self.tree)
        self.assertEqual(verify.tree_differences(nodes, nodes), (0, []))
        for path, fields in nodes.items():
            missing = dict(nodes)
            del missing[path]
            self.assertTrue(verify.tree_differences(nodes, missing)[1])
            for key, value in fields.items():
                for edit in ({**fields, key: value + b'x'}, {k: v for k, v in fields.items() if k != key}):
                    with self.subTest(path=path, key=key):
                        _, issues = verify.tree_differences(nodes, {**nodes, path: edit})
                        self.assertEqual(issues, [f'Property missing or different · {path} · {key}'])
        _, issues = verify.tree_differences(nodes, {**nodes, '/LOCAL_DATA': {'secret': b'content'}})
        self.assertEqual(issues, ['Extra nodes in the tree'])

    def test_ambiguous_or_partial_capture(self):
        bad = [self.tree[:-1], self.tree + b'\0', self.tree[:39], bytes(16385),
               self.extra((b'bootargs', b'first')), self.extra((b'new', b''), (b'new', b'')),
               self.extra(suffix=bytes(4)), self.tree.replace(b'chosen\0', b'cho/en\0', 1)]
        for data in bad:
            with self.assertRaises(ValueError):
                verify.compare_fdt(self.tree, data)
        for offset in (19, 27, 31, 40, 55):
            data = bytearray(self.tree)
            data[offset] ^= 1
            self.assertTrue(verify.compare_fdt(self.tree, bytes(data))[1])

    @requires_ram
    def test_cli_hides_local_fields(self):
        def run(data, *extra):
            with tempfile.TemporaryDirectory() as tmp:
                copy = Path(tmp)/'LOCAL_DATA.dtb'
                copy.write_bytes(data)
                result = subprocess.run(['python3', '-B', firmware.HERE/'offline.py', '--json', '--tree',
                                         copy, *extra], capture_output=True)
                self.assertNotIn(b'LOCAL_DATA', result.stdout + result.stderr)
                return result
        raw = self.extra((b'LOCAL_DATA', b'LOCAL_DATA'))
        cmd = run(raw)
        self.assertEqual(cmd.returncode, 1)
        doc = json.loads(cmd.stdout)
        self.assertTrue(doc['differences'])
        self.assertFalse(doc['physical_trial'])
        self.assertFalse(doc['tree']['identical_bytes'])
        self.assertEqual(run(raw[:-1]).returncode, 2)
        self.assertEqual(run(raw, '--bench-return', 'other').returncode, 2)
        self.assertEqual(run(self.tree).returncode, 0)


class OfflineTests(unittest.TestCase):
    @requires_dtb
    def test_soc_window(self):
        nodes = verify.read_tree(firmware.TREE.read_bytes())
        self.assertEqual(verify.check_soc(nodes), 23)
        changed = dict(nodes)
        uart = changed.pop('/soc/uart@2000')
        with self.assertRaises(ValueError):
            verify.check_soc(changed)
        changed['/soc/uart'] = uart
        with self.assertRaises(ValueError):
            verify.check_soc(changed)
        for path, key, data in (
                ('/soc', 'ranges', '000000001810000000020000'),
                ('/soc', '#size-cells', '00000002'),
                ('/soc/uart@2000', 'reg', '00002010' '00000100'),
                ('/soc/uart@2000', 'reg', '00002000' '00000101'),
                ('/soc/timer@3200', 'reg', '00003200' '00000000'),
                (verify.GPIO, 'reg', '00003300' '0000001c' '0001ffff' '00000002'),
                (verify.GPIO, 'reg', '00003300' '0000001c' '00003338')):
            changed = dict(nodes)
            changed[path] = {**nodes[path], key: bytes.fromhex(data)}
            with self.subTest(path=path, key=key, data=data), self.assertRaises(ValueError):
                verify.check_soc(changed)

    @requires_dtb
    def test_gmac_route(self):
        nodes = verify.read_tree(firmware.TREE.read_bytes())
        verify.check_gmac(nodes)
        mac = '/soc/ethernet@12000'
        cpu = '/ethernet-switch@1b000000/ethernet-ports/port@9'
        other = '/soc/ethernet@14000'
        for path, field, bad in (
                (mac, 'status', b'disabled\0'), (mac, 'reg', nodes[other]['reg']),
                (mac, 'interrupt-parent', nodes[mac]['phandle']),
                (mac, 'interrupts', nodes['/ethernet-switch@1b000000']['interrupts']),
                (mac, 'clocks', nodes[mac]['resets']), (mac, 'resets', nodes[other]['resets']),
                (other, 'status', b'okay\0'), (other, 'phandle', nodes[mac]['phandle']),
                (cpu, 'status', b'disabled\0'), (cpu, 'ethernet', b'\0' * 4), (cpu, 'phy-mode', b'mii\0'),
                (cpu + '/fixed-link', 'speed', bytes.fromhex('00000064')),
                ('/soc/reset-controller@600', 'compatible', b'snps,dw-high-reset\0')):
            changed = dict(nodes)
            changed[path] = {**nodes[path], field: bad}
            with self.subTest(path=path, field=field), self.assertRaises(ValueError):
                verify.check_gmac(changed)

    @requires_ram
    def test_local_report(self):
        report = offline.report()
        self.assertFalse(report['physical_trial'])
        self.assertEqual(report['sha256'], firmware.sha(firmware.IMAGE.read_bytes()))

    @requires_dtb
    def test_dsa_and_i2c(self):
        switch = '/ethernet-switch@1b000000/'
        for path, key in (('i2c@b4', 'realtek,scl'), ('i2c@b8', 'reg'), ('ethernet-ports/port@9', 'reg')):
            nodes = verify.read_tree(firmware.TREE.read_bytes())
            nodes[switch+path][key] = b'\xff'*4
            with self.assertRaises(ValueError):
                verify.check_tree(nodes)
        nodes = verify.read_tree(firmware.TREE.read_bytes())
        nodes[switch+'i2c@b4/client@55'] = {}
        with self.assertRaises(ValueError):
            verify.check_tree(nodes)

    @requires_ram
    def test_built_image(self):
        firmware.verify()

    @requires_ram
    def test_corruption(self):
        data = firmware.IMAGE.read_bytes()
        for i, msg in [(16, 'header CRC'), (71, 'payload CRC')]:
            with self.subTest(offset=i):
                changed = bytearray(data)
                changed[i] ^= 1
                with self.assertRaisesRegex(ValueError, msg):
                    firmware.check_image(bytes(changed),firmware.TREE.read_bytes())
        with self.assertRaisesRegex(ValueError, 'payload CRC'):
            firmware.check_image(data[:-1],firmware.TREE.read_bytes())

    @requires_dtb
    def test_wrong_board(self):
        original = firmware.TREE.read_bytes()
        with self.assertRaisesRegex(ValueError, 'board'):
            verify.verify_tree(original.replace(b'ubnt,uf-wifi\0', b'ubnt,xx-wifi\0'))

    @unittest.skipUnless(firmware.IMAGE.is_file(), 'No UF-WIFI-RAM.uImage here')
    @unittest.skipUnless(shutil.which('sb') and shutil.which('rb'), 'lrzsz not installed')
    def test_local_ymodem(self):
        image = firmware.IMAGE
        with tempfile.TemporaryDirectory() as dest:
            processes = []
            rx, to_rx = os.pipe()
            tx, to_tx = os.pipe()
            try:
                try:
                    for argv, cwd, rd, wr in [
                        (['rb', '-q', '-b'], dest, rx, to_tx),
                        (['sb', '-q', '-b', '-k', image.name], image.parent, tx, to_rx),
                    ]:
                        processes.append(subprocess.Popen(argv, cwd=cwd, stdin=rd,
                                                          stdout=wr, stderr=subprocess.PIPE))
                finally:
                    for fd in (rx, to_rx, tx, to_tx):
                        os.close(fd)
                for proc in processes:
                    err = proc.communicate(timeout=20)[1]
                    self.assertEqual(proc.returncode, 0, err)
                self.assertEqual(image.read_bytes(), (Path(dest)/image.name).read_bytes())
            finally:
                for proc in processes:
                    if proc.poll() is None:
                        proc.kill()
                        proc.communicate()

    def test_byte_at_a_time_capture(self):
        from io import BytesIO
        data = b'.' * 800 + b'Linux version ' + b'.' * 1200
        out, messages = Mock(wraps=BytesIO()), []
        with patch.object(capture.time, 'monotonic', return_value=100), \
                patch.object(capture.select, 'select', return_value=([17], [], [])), \
                patch.object(capture.os, 'read', side_effect=[bytes([v]) for v in data] + [b'']):
            capture.capture(17, out, 10, messages.append)
        self.assertEqual(messages, ['Serial input detected', 'Linux startup'])
        self.assertEqual(out.getvalue(), data)
        self.assertLessEqual(out.flush.call_count, 3)

    def test_rx_only(self):
        master, slave = pty.openpty()
        try:
            old = termios.tcgetattr(slave)
            packet = b'U-Boot 2011.12 (synthetic)\r\nexample-private-text\r\n' + bytes(range(256))
            with tempfile.TemporaryDirectory() as d:
                with capture.receive_port(os.ttyname(slave)) as fd, capture.new_log(Path(d)) as out:
                    params = termios.tcgetattr(fd)
                    self.assertEqual(params[4:6], [termios.B115200]*2)
                    self.assertFalse(params[2] & (termios.CRTSCTS | termios.PARENB | termios.CSTOPB))
                    self.assertEqual(params[2] & termios.CSIZE, termios.CS8)
                    os.write(master, packet)
                    events = []
                    capture.capture(fd, out, .15, events.append)
                    self.assertEqual(events, ['Serial input detected', 'U-Boot 2011.12'])
                    self.assertFalse(select.select([master], [], [], 0)[0])
                log = Path(out.name)
                self.assertEqual(stat.S_IMODE(log.stat().st_mode), 0o600)
                self.assertEqual(log.read_bytes(), packet)
                self.assertEqual(termios.tcgetattr(slave), old)
        finally:
            os.close(slave)
            os.close(master)


if __name__ == "__main__":
    unittest.main()
