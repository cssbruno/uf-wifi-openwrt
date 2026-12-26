"""Synthetic OLT planning, readback and archived traffic. No live device."""
from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
from io import StringIO
import json
import re
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import DATA, EXAMPLES, GPON
import olt_profile as plan

HERE = GPON
CRC = 'ad9a5e23'
EXAMPLE = EXAMPLES/'olt-profile.json'
TABLE = plan.queue_profile.GUEST
load = plan.queue_profile.load


class ServiceIntervals(unittest.TestCase):
    def setUp(self):
        self.profile = load(EXAMPLE)
        self.scheduler = load(TABLE)
        self.record = load(EXAMPLES/'service-series.json')
        self.rows = self.record['readings']

    def check(self, changed=None):
        return plan.check_intervals(self.profile, CRC, self.scheduler, self.record, changed)

    def test_recovery_dynamic(self):
        result = self.check()
        self.assertFalse(result['differences'] or result['missing_items'] or result['physical_trial'])
        self.assertEqual([r['session']['generation'] for r in result['intervals']], [9, 10, 11])
        self.profile['assignments']['onu_id'] = 42
        self.assertEqual(self.check()['differences'], ['Reading 3 · OLT · onu_id outside the profile'])

    def test_changed_plan(self):
        changed = deepcopy(self.profile)
        changed['service'].update(untagged=False, vlans=[600], encrypted=True)
        for row in self.rows[1:]:
            row['olt']['service'].update(untagged=False, vlans=[600], encrypted=True)
            row['engine'] = row['engine'].replace('encrypted=0', 'encrypted=1')
            for k in ('before', 'after'):
                row['onu'][k] = row['onu'][k].split('encrypted=')[0] + 'encrypted=1 untagged=0 vlans=600'
        self.assertTrue(self.check()['differences'])
        result = self.check(changed)
        self.assertFalse(result['differences'] or result['missing_items'])
        self.assertEqual([r['route'] for r in result['intervals']], [2, 1, 1])
        changed['olt']['port'] = 'other'
        self.assertTrue(self.check(changed)['differences'])

    def test_uncertainty_and_deadline(self):
        first = self.rows[0]
        for error, allowed in ((1000, True), (1001, False), (2**64-1, False)):
            first['olt']['error_ns'] = error
            self.assertEqual(not self.check()['differences'], allowed)
        first['olt']['error_ns'] = 0
        for limit in (499, 500, 501):
            self.record['limit_ns'] = limit
            self.assertEqual(not self.check()['differences'], limit == 501)
        for name, time in (('start_ns', 102001), ('end_ns', 102499)):
            before = first['onu'][name]
            first['onu'][name] = time
            self.assertTrue(self.check()['differences'])
            first['onu'][name] = before

    def test_service_withdrawal(self):
        second = self.rows[1]
        for time in (105250, 199750, 203000):
            second['withdrawal']['ns'] = time
            self.assertTrue(self.check()['differences'])
        second['withdrawal'] = dict(ns=195000, onu=self.rows[0]['onu']['after'])
        self.assertTrue(self.check()['differences'])
        second['withdrawal'] = None
        self.assertTrue(self.check()['missing_items'])

    def test_stale_session_even_when_all_readers_agree(self):
        for index, old, new in ((1, 'revision=6', 'revision=4'), (1, 'epoch=2', 'epoch=3'),
                                (1, 'generation=10', 'generation=9'), (2, 'epoch=3', 'epoch=2')):
            row = self.rows[index]
            self.rows[index] = json.loads(json.dumps(row).replace(old, new))
            self.assertTrue(self.check()['differences'])
            self.rows[index] = row

    def test_every_engine_field(self):
        row = self.rows[0]
        original = row['engine']
        for k, v in plan.gem_history.parse(original).items():
            if k in plan.gem_history.TIMES:
                continue
            row['engine'] = original.replace(f' {k}={v}', f' {k}={v+1}')
            self.assertTrue(self.check()['differences'], k)
        for item in ('', original + ' extra=0', original.replace('first=102100', 'first=102451'),
                     original.replace('last=102450', 'last=102501'), original.replace('sid_tx=87', 'sid_tx=128'),
                     original.replace('epoch=2', 'epoch=02'), original.replace('encrypted=0', 'encrypted=2')):
            row['engine'] = item
            with self.assertRaises(ValueError):
                self.check()

    def test_missing_observations(self):
        row = self.rows[1]
        for obj, key in ((row, 'engine'), (row['onu'], 'before'), (row['onu'], 'after'),
                         (row['olt'], 'service'), (row['olt']['service'], 'encrypted')):
            old, obj[key] = obj[key], None
            self.assertTrue(self.check()['missing_items'])
            obj[key] = old
        row['onu']['after'] = row['onu']['before'].replace('encrypted=0', 'encrypted=?')
        self.assertTrue(self.check()['differences'])
        row['onu']['after'] = 'binding=unavailable'
        self.assertTrue(self.check()['missing_items'])

    def test_invalid_provenance_and_types(self):
        for obj, key, bad in ((self.record, 'source', 'bench'), (self.record, 'crc32', '12345678'),
                              (self.record, 'limit_ns', True), (self.scheduler, 'source', 'bench'),
                              (self.rows[1], 'event', 'initial'), (self.rows[1]['olt'], 'error_ns', -1),
                              (self.rows[1]['onu'], 'start_ns', 0), (self.rows[1]['withdrawal'], 'ns', 1.5)):
            old, obj[key] = obj[key], bad
            with self.assertRaises(ValueError):
                self.check()
            obj[key] = old
        self.rows[0]['olt']['extra'] = 'private'
        with self.assertRaisesRegex(ValueError, 'Invalid fields'):
            self.check()


class Profile(unittest.TestCase):
    def setUp(self):
        self.profile = load(EXAMPLE)
        self.prep = dict(omci=load(EXAMPLES/'omci-profile.json'), scheduler=load(TABLE))
        self.capture = dict(olt=load(EXAMPLES/'olt.json'), onu=(EXAMPLES/'onu.status').read_bytes(),
                            queues=load(EXAMPLES/'queues.json'), wan=(EXAMPLES/'wan.status').read_bytes())
        self.run_data = dict(traffic=(EXAMPLES/'traffic.json').read_bytes(),
                             series=(DATA/'recoveries.zip').read_bytes())

    def check(self, *, include_traffic=False, **changes):
        args = {**self.prep, **self.capture, **(self.run_data if include_traffic else {}), **changes}
        return plan.check(self.profile, CRC, **args)

    def issues(self, **changes):
        return ' '.join(self.check(**changes)['differences'])

    def test_blank_and_each_single_missing_field(self):
        blank = plan.check(load(HERE/'olt-profile.json'), CRC)
        self.assertEqual(len(blank['missing_items']), 37)
        self.assertIsNone(blank['additional_authentication'])
        for path in blank['missing_items']:
            doc = deepcopy(self.profile)
            group, _, key = path.rpartition('.')
            (doc[group] if group else doc)[key] = None
            answer = plan.check(doc, CRC, **self.prep)
            self.assertEqual(answer['missing_items'], [path])
            self.assertEqual(answer['stage'], 'sheet')

    def test_strict_schema(self):
        for group, key, value in (('registration', 'own_registration', 1), ('olt', 'model', '\n'),
                                  ('registration', 'password', 'do-not-record'), ('assignments', 'onu_id', True),
                                  ('assignments', 'alloc_id', 255), ('assignments', 'gem', 'onu_id'),
                                  ('service', 'vlans', [600, 600]), ('service', 'vlans', [600, 3]),
                                  ('service', 'vlans', [True]), ('service', 'vlans', [4084]),
                                  ('service', 'sid_rx', 128), ('goals', 'loss_max_ppm', 1000001),
                                  ('goals', 'upstream_min_kbit_s', 1.5), ('access', 'vlan', -1)):
            doc = deepcopy(self.profile)
            doc[group][key] = value
            with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                plan.inspect_plan(doc, CRC)
        del self.profile['registration']['olt_reading']
        with self.assertRaises(ValueError):
            self.check()

    def test_method_scope_and_labels(self):
        self.profile['olt']['model'] = 'reserved label'
        for method, extra in [('sn_only', False), ('sn_with_password', True), ('other', None)]:
            self.profile['registration']['method'] = method
            result = plan.check(self.profile, CRC)
            self.assertIs(result['additional_authentication'], extra)
            self.assertEqual(bool(result['differences']), method == 'other')
            self.assertNotIn('reserved', str(result))
        for flag in ('scope_confirmed', 'own_registration', 'olt_reading'):
            self.profile['registration'][flag] = False
            self.assertIn(flag, self.issues(include_traffic=True))

    def test_incompatible_profile_fields(self):
        self.profile.update(crc32='deadbeef')
        self.profile['assignments']['gem'] = 427
        self.profile['service'].update(gal='missing', vlans=[], untagged=False,
                                       omci='extended', inventory='basic')
        self.assertEqual(len(plan.inspect_plan(self.profile, CRC)[1]), 6)

    def test_no_partial_group(self):
        for changes in (dict(omci=None), dict(scheduler=None), dict(olt=None), dict(onu=None),
                        dict(queues=None), dict(traffic=b''), dict(series=b''), dict(wan=None, **self.run_data)):
            with self.assertRaises(ValueError):
                self.check(**changes)

    def test_planning_and_partial_upload(self):
        report = plan.check(self.profile, CRC, **self.prep)
        self.assertEqual(report['stage'], 'planning')
        self.assertEqual(report['differences'], [])
        self.assertEqual(report['selection'], dict(route=2, physical_queue_us=75, selector_ds=2, slot=17, traffic=2))
        self.assertEqual(report['omci'], dict(requests=13, last_change_format='basic',
                         mib_readings=[dict(request=1, format='basic', lines=10, read_count=1)]))
        self.assertFalse(report['physical_trial'])

    def test_omci_reset_removes_objects_and_assignment(self):
        problems = self.issues(omci=load(EXAMPLES/'omci-sequence.json'))
        for name in ('T-CONT', '268', '266', '272'):
            self.assertIn(name, problems)

    def test_omci_ambiguous_set_and_known_absence(self):
        requests = self.prep['omci']['requests']
        requests.append(dict(requests[8], format='extended'))
        self.assertIn('effect of the Set', self.issues())
        del requests[10:]
        self.prep['omci'].update(gal=None, iw=None)
        self.assertIn('gal', self.issues())
        self.profile['service'].update(gal='missing', iw='missing')
        self.assertFalse(self.issues())

    def test_unusable_schedulers(self):
        scheduler = self.prep['scheduler']
        for change in (dict(crc32='abcd1234'), dict(slot_omcc=17), dict(sid_omcc=57),
                       dict(routes=scheduler['routes'][:1]), dict(routes=scheduler['routes']*2)):
            self.assertIn('Scheduler', self.issues(scheduler=dict(scheduler, **change)))
        scheduler['routes'][2]['selector_ds'] = 4
        self.assertIn('Scheduler', self.issues())

    def test_another_valid_offer_is_not_the_planned_route(self):
        queues = self.capture['queues']
        for row in [queues['offer'], *queues['readings']]:
            row.update(sid_rx=57, sid_tx=88)
        result = self.check(include_traffic=True)
        self.assertEqual(result['observed_route'], 3)
        self.assertIn('another scheduler route', result['differences'][0])
        self.assertNotIn('traffic', result)

    def test_explicit_and_implicit_alloc_id(self):
        self.profile['assignments'].update(onu_id=42, alloc_id=1451, gem='dynamic')
        self.assertFalse(self.issues())
        self.profile['assignments']['alloc_id'] = 'onu_id'
        self.assertIn('slot', self.issues())
        self.prep['scheduler']['slot_omcc'] = self.capture['queues']['slot_omcc'] = 17
        self.capture['olt']['alloc_id'] = self.capture['queues']['offer']['alloc_id'] = 42
        self.capture['onu'] = self.capture['onu'].replace(b'alloc_id=1451', b'alloc_id=42')
        self.assertFalse(self.issues())
        self.profile['assignments']['alloc_id'] = 'dynamic'
        self.assertTrue(plan.compare_assignment(self.profile, plan.offline.normalize(self.capture['olt'])))

    def test_matching_readbacks_can_disagree_with_plan(self):
        onu = self.capture['onu']
        self.capture['olt']['encrypted'] = True
        self.assertIn('outside the profile', self.issues(onu=onu.replace(b'encrypted=0', b'encrypted=1')))
        self.assertIn('not confirmed', self.issues(onu=onu.replace(b'encrypted=0', b'encrypted=?')))

    def test_wrong_generation_or_retired_wan(self):
        wan = self.capture['wan']
        for bad in (wan.replace(b'generation=9', b'generation=8'),
                    wan.replace(b'up=1 carrier=1 ipv4=1 stale=0', b'up=0 carrier=0 ipv4=1 stale=1'),
                    wan.replace(b'v2', b'v1').replace(b' stale=0', b'')):
            self.assertTrue(self.issues(include_traffic=True, wan=bad))
        self.assertFalse(self.check(wan=None)['wan_given'])

    def test_traffic_matches_grant_and_thresholds(self):
        row = self.check(include_traffic=True)
        self.assertFalse(row['differences'])
        self.assertEqual((row['generation'], row['traffic']['round'], row['traffic']['dns_queries']), (9, 2, 4))
        self.profile['goals'].update(ip_mtu=1492, rtt_p95_max_us=98, upstream_min_kbit_s=100000)
        self.assertEqual(len(self.check(include_traffic=True)['differences']), 3)

    def test_exact_thresholds_without_rounding(self):
        targets = dict(self.profile['goals'], loss_max_ppm=1000, rtt_p95_max_us=100)
        row = dict(mtu_ipv4=1500, ipv4_df_rejected=1501, udp=dict(p95_ns=100000, lost=1, sent=1000),
                   tcp=dict(bytes_per_direction=125000, upstream_ns=1000000000, downstream_ns=1000000000))
        self.assertEqual(plan.check_targets(targets, row), [])
        row['udp'].update(p95_ns=100001, sent=999)
        row['tcp'].update(upstream_ns=1000000001, downstream_ns=1000000001)
        self.assertEqual(len(plan.check_targets(targets, row)), 4)

    def test_unmatched_or_broken_traffic(self):
        for changes in (dict(traffic=b'{}'), dict(series=b'invalid'), dict(series=self.run_data['series']+b' '),
                        dict(wan=self.capture['wan'].replace(b'ifindex=7', b'ifindex=8'))):
            args = {**self.run_data, **changes}
            with self.assertRaises(ValueError):
                self.check(**args)
        self.profile['access']['method'] = 'pppoe'
        with self.assertRaises(ValueError):
            self.check(include_traffic=True)

    def test_all_paths_must_fit_queue_window(self):
        rows = self.capture['queues']['readings']
        ready = re.findall(rb'"Path ready pon0(?:\.600)? dhcp=[02] .* ns=(\d+)"', self.run_data['traffic'])
        for index, boundary in [(3, int(ready[0])), (5, int(ready[2]))]:
            old = rows[index]['ns']
            rows[index]['ns'] = boundary
            with self.assertRaisesRegex(ValueError, 'Queues'):
                self.check(include_traffic=True)
            rows[index]['ns'] = old

    def test_console_reconstructs_exact_exports(self):
        import test_vm
        trials = []
        plan.offline.qemu_series(self.run_data['series'], CRC, captures=trials)
        raw = trials, self.run_data['traffic'], json.dumps(self.capture['queues']).encode()
        with patch.object(test_vm, 'replay_guest', return_value=raw) as replay:
            result = plan.from_guest(TABLE, EXAMPLES/'queues.json')
            replay.assert_called_once_with(TABLE, EXAMPLES/'queues.json')
        self.assertEqual(result['series'], self.run_data['series'])
        self.assertFalse(plan.check(self.profile, CRC, **self.prep, olt=self.capture['olt'], **result)['differences'])
        with patch.object(test_vm, 'replay_guest', side_effect=RuntimeError('private')):
            with self.assertRaisesRegex(ValueError, '^QEMU header .* inconsistent$'):
                plan.from_guest(TABLE, TABLE)

    def test_cli_exit_codes_and_privacy(self):
        def run(path, expected, *args):
            out, err = StringIO(), StringIO()
            with patch.object(sys, 'argv', ['olt_profile', '--profile', str(path), *args]), \
                    patch.object(plan.offline, 'report', return_value={'crc32': CRC}), \
                    redirect_stdout(out), redirect_stderr(err):
                try:
                    code = plan.main()
                except SystemExit as exc:
                    code = exc.code
            self.assertEqual(code, expected)
            self.assertNotIn('private', out.getvalue()+err.getvalue())
            if code == 2:
                self.assertFalse(out.getvalue())
            else:
                self.assertFalse(json.loads(out.getvalue())['console_checked'])
        run(EXAMPLE, 0)
        service = ('--service-series', str(EXAMPLES/'service-series.json'))
        run(EXAMPLE, 0, *service, '--scheduler', str(TABLE))
        run(EXAMPLE, 2, *service)
        run(EXAMPLE, 2, '--profile-after', str(EXAMPLE))
        run(EXAMPLE, 2, *service, '--scheduler', str(TABLE), '--wan', str(EXAMPLES/'wan.status'))
        run(HERE/'olt-profile.json', 1)
        run(EXAMPLE, 2, '--qemu-capture', 'a', 'b', '--wan', str(EXAMPLES/'wan.status'))
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/'test'
            for data in (b'{"private":1,"private":2}', b'{"private":1}', b'null', b'[', b'\xff'):
                path.write_bytes(data)
                run(path, 2)
                self.assertEqual(path.read_bytes(), data)


if __name__ == '__main__':
    unittest.main()
