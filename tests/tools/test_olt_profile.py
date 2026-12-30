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

    def test_onu_id_is_stable_until_registration(self):
        row = self.rows[1]
        row['olt']['service']['onu_id'] = 44
        for side in ('before', 'after'):
            row['onu'][side] = row['onu'][side].replace('onu_id=42 ', 'onu_id=44 ')
        row['engine'] = row['engine'].replace('onu_id=42 ', 'onu_id=44 ')
        self.assertEqual(self.check()['differences'], ['Reading 2 · ONU-ID changed without a new registration'])
        row['event'] = 'new_registration'
        for index, epoch in ((1, 3), (2, 4)):
            self.rows[index] = json.loads(json.dumps(self.rows[index]).replace(f'epoch={epoch-1}', f'epoch={epoch}'))
        self.assertFalse(self.check()['differences'])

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

    def test_reconfiguration_can_select_the_second_tcont(self):
        changed = deepcopy(self.profile)
        update = dict(tcont=32770, queue_us=32776)
        changed['service'].update(update)
        self.scheduler['tcont_range'] = dict(first=32769, count=2)
        routes = self.scheduler['routes']
        routes.append(dict(routes[1], **update, slot=18, local_us=12))
        for row in self.rows[1:]:
            row['olt']['service'].update(update)
            for side in ('before', 'after'):
                line = row['onu'][side].replace('tcont=32769 ', 'tcont=32770 ')
                row['onu'][side] = line.replace('queue_us=32770 ', 'queue_us=32776 ')
        result = self.check(changed)
        self.assertFalse(result['differences'] or result['missing_items'])
        self.assertEqual([r['route'] for r in result['intervals']], [2, 4, 4])
        del self.scheduler['tcont_range']
        with self.assertRaisesRegex(ValueError, 'T-CONT'):
            self.check(changed)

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

    def test_omci_notification_format_is_independent_of_service_changes(self):
        omci = self.prep['omci']
        omci['capabilities'] = ['fec_pm']
        omci['requests'].append({'class': 287, 'instance': 0, 'operation': 'get', 'format': 'basic', 'mask': 'c000'})
        report = plan.check(self.profile, CRC, **self.prep)
        self.assertFalse(report['differences'])
        self.assertEqual(report['omci']['last_change_format'], 'basic')
        self.assertEqual(report['omci']['notifications'], dict(format='extended', first_extended_request=6))
        self.assertIn(312, report['omci']['catalog']['classes'])
        self.assertIn(16, report['omci']['catalog']['messages'])

    def test_omci_pm_clock(self):
        omci = self.prep['omci']
        omci['capabilities'] = ['fec_pm']
        omci['requests'].extend([
            {'class': 256, 'instance': 0, 'operation': 'synchronize_time', 'format': 'basic',
             'mask': '0000', 'pm_offset_s': 899},
            {'class': 2, 'instance': 0, 'operation': 'get', 'format': 'basic',
             'mask': '8000', 'elapsed_ms': 1510}])
        report = plan.check(self.profile, CRC, **self.prep)
        self.assertFalse(report['differences'])
        self.assertEqual(report['omci']['pm_clock'], dict(sync_request=14, interval=1, remaining_ms=899490))

    def test_omci_alarm_readings(self):
        omci = self.prep['omci']
        get = {'class': 2, 'instance': 0, 'operation': 'get_all_alarms', 'format': 'basic', 'mask': '0000'}
        more = dict(get, operation='get_all_alarms_next')
        omci['requests'].extend((get, more))
        report = plan.check(self.profile, CRC, **self.prep)
        self.assertFalse(report['differences'])
        self.assertEqual(report['omci']['alarm_readings'], [
            dict(request=14, format='basic', mode=0, count=0, max_count=0, next_requests=1)])
        more['elapsed_ms'] = 60000
        self.assertIn('Alarm snapshot expired', self.issues())
        omci['capabilities'] = ['ani_rx_power']
        get.update(ani_arc=1, alarm_mode=0, alarm_count=1)
        more.update(elapsed_ms=59999, alarm_class=263, alarm_instance=1)
        report = plan.check(self.profile, CRC, **self.prep)
        self.assertFalse(report['differences'])
        self.assertEqual(report['omci']['alarm_readings'][0]['records'],
                         [{'index': 0, 'class': 263, 'instance': 1}])
        get['alarm_mode'] = 1
        self.assertIn('Alarm count exceeds', self.issues())

    def test_omci_reset_removes_objects_and_assignment(self):
        problems = self.issues(omci=load(EXAMPLES/'omci-sequence.json'))
        for name in ('T-CONT', '268', '266', '272'):
            self.assertIn(name, problems)

    def test_omci_zero_is_an_instance(self):
        self.profile['service'].update(gal=0, iw=0)
        omci = self.prep['omci']
        omci.update(gal=0, iw=0)
        for row in omci['requests']:
            if row['class'] in (266, 272):
                row['instance'] = 0
        self.assertFalse(self.issues())

    def test_omci_subscriber_service_identity(self):
        omci = load(EXAMPLES/'omci-subscriber.json')
        service = dict(self.profile['service'], ctp=32, gal=0, iw=0, queue_us=32768, queue_ds=1)
        self.assertFalse(plan.check_omci(service, omci)[1])
        for field, value in (('queue_us', 1), ('queue_us', 32770), ('queue_ds', 32768), ('queue_ds', 3)):
            self.assertIn('queue outside', ' '.join(plan.check_omci(dict(service, **{field: value}), omci)[1]))
        rows = omci['requests']
        primary = next(row for row in rows if row['class'] == 266 and row['instance'] == 0)
        rows.append(dict(primary, operation='delete'))
        self.assertIn('class 266 missing', ' '.join(plan.check_omci(service, omci)[1]))
        rows.append(dict(primary, operation='create', instance=2, ctp=32, gal=0))
        rows.append(dict(primary, operation='delete', instance=1))
        rows.append(dict(primary, ctp=33, gal=0))
        problems = ' '.join(plan.check_omci(service, omci)[1])
        self.assertIn('points to another service', problems)
        omci['requests'] = [r for r in rows if (r['class'], r['instance']) != (262, service['tcont'])]
        self.assertIn('T-CONT Set missing', ' '.join(plan.check_omci(service, omci)[1]))

    def test_omci_ambiguous_set_and_known_absence(self):
        requests = self.prep['omci']['requests']
        requests.append(dict(requests[8], format='extended'))
        self.assertIn('effect of the Set', self.issues())
        del requests[10:]
        self.prep['omci'].update(gal=None, iw=None)
        self.assertIn('gal', self.issues())
        self.profile['service'].update(gal='missing', iw='missing')
        self.assertFalse(self.issues())

    def subscriber_plan(self):
        omci = self.prep['omci']
        omci['subscriber'] = dict(ethernet=257, veip=1537, tconts=2, queue_tconts='uf-wifi',
                                  queues=[*range(32768, 32784), 35])
        # One T-CONT Set, then CTP, GAL, Ethernet IW and the two bridge legs.
        rows = omci['requests'] = omci['requests'][8:12]
        rows.extend(dict(rows[1], **{'class': cls, 'instance': i}) for cls, i in ((45, 1), (47, 1), (47, 2)))
        return omci

    def test_subscriber_data_needs_the_final_bridge(self):
        omci = self.subscriber_plan()
        rows = omci['requests']
        self.assertFalse(self.issues())
        for end in rows[-3:]:
            rows.append(dict(end, operation='delete'))
            result = plan.check(self.profile, CRC, **self.prep)
            self.assertIn('bridge', ' '.join(result['differences']))
            self.assertNotIn('selection', result)
            rows.append(end)
            self.assertFalse(self.issues())

    def test_multicast_port_cannot_replace_a_subscriber_port(self):
        rows = self.subscriber_plan()['requests']
        port = rows[-1]
        rows.append(dict(port, instance=0xffff))
        self.assertFalse(self.issues())
        rows.append(dict(port, operation='delete'))
        result = plan.check(self.profile, CRC, **self.prep)
        self.assertIn('two bridge ports', ' '.join(result['differences']))
        self.assertNotIn('selection', result)
        rows.append(dict(port, instance=0))
        self.assertFalse(self.issues())

    def test_multicast_or_undeclared_iw_cannot_supply_data(self):
        omci = self.subscriber_plan()
        omci['iw'] = None
        self.profile['service']['iw'] = 'missing'
        rows = omci['requests']
        rows[3].update(ctp=325, gal=1)
        self.assertIn('declared missing', self.issues())
        rows[1]['direction'] = 'downstream'
        rows[3]['class'] = 281
        for trace in (rows, rows[:4]):
            result = plan.check(self.profile, CRC, **dict(self.prep, omci=dict(omci, requests=trace)))
            self.assertIn('class 266', ' '.join(result['differences']))
            self.assertNotIn('selection', result)

    def test_active_tcont_and_queue_owner(self):
        omci = self.subscriber_plan()
        service = self.profile['service']
        def issues():
            return ' '.join(plan.check_omci(service, omci)[1])
        service['queue_us'] = 0x8007
        self.assertFalse(issues())
        service['queue_us'] = 0x8008
        self.assertIn('another T-CONT', issues())
        service['tcont'] = 0x8002
        self.assertIn('T-CONT Set missing', issues())
        omci['requests'].insert(1, dict(omci['requests'][0], instance=0x8002))
        self.assertFalse(issues())
        service['tcont'] = 0x8003
        self.assertIn('outside the inventory', issues())
        service['tcont'] = 0x8001
        sub = omci['subscriber']
        sub.update(queues=[0x8008, 35, 0x8007], queue_tconts=[0x8001, 0x8002])
        self.assertFalse(issues())
        del sub['queue_tconts']
        self.assertIn('not confirmed', issues())
        sub['tconts'] = 1
        omci['requests'].pop(1)
        self.assertFalse(issues())

    def test_unused_tcont_in_table_and_capture(self):
        self.subscriber_plan()
        scheduler, record = self.prep['scheduler'], self.capture['queues']
        extra = dict(tcont=32770, ctp=326, queue_us=32776, slot=18, sid_rx=54, sid_tx=89)
        scheduler['routes'].append(dict(scheduler['routes'][1], **extra, local_us=12))
        record['routes'].append(dict(record['routes'][1], **extra))
        result = self.check()
        self.assertFalse(result['differences'])
        self.assertEqual(result['observed_route'], 2)
        self.assertEqual(result['selection']['route'], 2)
        # The additional route may also be selected when its own T-CONT
        # is assigned. No borrowing another T-CONT's slot or queue.
        active = scheduler['routes'][3]
        self.assertEqual(plan.queue_profile.select(scheduler, CRC, active, False,
                                                   tconts=range(32769, 32771))['route'], 4)
        active['tcont'] = 32771
        self.assertIn('Scheduler', self.issues())
        active['tcont'] = 32770
        active['local_us'] = 11
        self.assertIn('Upstream queue', self.issues())
        active['local_us'] = 12
        scheduler['tcont_range'] = dict(first=32769, count=3)
        self.assertIn('differs from the inventory', self.issues())
        scheduler['tcont_range']['count'] = 2
        self.assertFalse(self.issues())
        record['tcont_range'] = dict(first=32769, count=1)
        with self.assertRaisesRegex(ValueError, 'differs from the inventory'):
            self.check()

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

    def test_traffic_revision_cannot_go_back_in_the_same_epoch(self):
        raw, series = self.run_data['traffic'], self.run_data['series']
        next_grant = b'epoch=2 revision=6 generation=10'
        self.assertIn(next_grant, raw)
        # A new grant can reuse revision 4, but cannot return to revision 3.
        for revision in (4, 3):
            changed = raw.replace(next_grant, f'epoch=2 revision={revision} generation=10'.encode())
            history, errors = plan.offline.compare_traffic(changed, CRC, series)
            if revision == 4:
                self.assertFalse(errors)
                self.assertTrue(history['series_checked'])
            else:
                self.assertIn('Revision went backwards', ' '.join(errors))
                self.assertFalse(history['series_checked'])
                with self.assertRaisesRegex(ValueError, 'Traffic does not match'):
                    self.check(include_traffic=True, traffic=changed)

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
