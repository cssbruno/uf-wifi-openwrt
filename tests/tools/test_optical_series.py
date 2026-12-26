"""Exercise the local time and power comparison using fictional readings."""
from itertools import product
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import DATA, EXAMPLES, GPON, offline_cli
import optical_series as optical
import rx_calibration as rx
import signal_history

HERE = GPON
CRC = 'ad9a5e23'
SIGNAL = DATA/'signal.json'
ONU = EXAMPLES/'onu-series.json'
METER = EXAMPLES/'meter-series.json'


class OpticalSeries(unittest.TestCase):
    def setUp(self):
        self.trace = SIGNAL.read_bytes()
        self.onu = json.loads(ONU.read_bytes())
        self.meter = json.loads(METER.read_bytes())
        self.spec = json.loads((EXAMPLES/'instrument.json').read_bytes())

    def compare(self):
        return optical.check(self.onu, self.meter, CRC, trace=self.trace)

    def pending(self, fragment):
        result = self.compare()
        self.assertIn(fragment, ' '.join(result['open_items']))
        self.assertNotIn('rx_error_max_db', result)
        self.assertNotIn('tx_error_max_db', result)

    def test_same_run(self):
        report = signal_history.verify(self.trace, CRC,
            traffic=(DATA/'signal-traffic.json').read_bytes(),
            series=(DATA/'signal-recoveries.zip').read_bytes())
        self.assertTrue(report['series_checked'])
        self.assertFalse(report['console_checked'])
        result = self.compare()
        self.assertEqual(result['open_items'], [])
        self.assertTrue(result['signal_checked'])
        self.assertFalse(result['physical_trial'])
        self.assertEqual(result['readings'], dict(before=2, after=2))
        self.assertEqual(result['rx_error_max_db'], '0.4')
        self.assertEqual(result['tx_error_max_db'], '0.3')
        self.assertNotIn('round', result)
        for key in ('loss', 'return'):
            delay = result['los_delays'][key]
            self.assertGreaterEqual(delay['minimum_ns'], 0)
            self.assertEqual(delay['maximum_ns'] - delay['minimum_ns'], 30)

    def test_no_cross_run(self):
        for key, value in [('round', 'other'), ('source', 'bench'), ('crc32', '00000000')]:
            other = dict(self.meter, **{key: value})
            with self.assertRaises(ValueError):
                optical.check(self.onu, other, CRC, trace=self.trace)
        with self.assertRaises(ValueError):
            optical.check(self.onu, self.meter, CRC)
        self.trace += b'\n'
        with self.assertRaises(ValueError):
            self.compare()

    def test_independent_input_never_proves_bench_test(self):
        self.meter['source'] = self.onu['source'] = 'bench'
        with self.assertRaises(ValueError):
            self.compare()
        self.onu['signal_sha256'] = self.trace = None
        result = self.compare()
        self.assertEqual(result['open_items'], [])
        self.assertFalse(result['signal_checked'] or result['physical_trial'])
        self.onu['crc32'] = self.meter['crc32'] = '00000000'
        self.pending('version')

    def test_malformed_values(self):
        for record, key, bad in [
                (self.meter, 'offset_ns', True), (self.meter, 'isolated', 1),
                (self.onu, 'los', [0, 1, 0]), (self.onu, 'uncertainty_ns', -1),
                (self.meter, 'point', '../../private'), (self.onu, 'epoch', 2**64),
                (self.onu, 'readings', self.onu['readings'] * 17),
                (self.onu['readings'][0]['tx'], 'dbm', 1.2),
                (self.meter['readings'][0]['rx'], 'uncertainty_db', '-0.001'),
                (self.onu['readings'][0], 'order', True),
                (self.onu['readings'][0]['rx'], 'ns', 1 << 63)]:
            with self.subTest(key=key):
                old, record[key] = record[key], bad
                try:
                    with self.assertRaises(ValueError):
                        self.compare()
                finally:
                    record[key] = old

    def test_partial_identification(self):
        for item, key in ((self.onu, 'board'), (self.onu, 'calibration'), (self.onu, 'transceiver'),
                          (self.meter, 'instrument'), (self.meter, 'olt'), (self.meter, 'point'),
                          (self.meter, 'bench_return')):
            old, item[key] = item[key], None
            self.pending(key)
            item[key] = old
        self.meter['isolated'] = False
        self.pending('isolation')

    def test_unknowns_are_not_zero(self):
        for record, key, reason in (
                (self.onu, 'uncertainty_ns', 'Clocks'), (self.meter, 'offset_ns', 'Clocks'),
                (self.meter, 'uncertainty_ns', 'Clocks'), (self.meter, 'attenuation_db', 'attenuation'),
                (self.meter, 'loss_ns', 'No evidence'), (self.onu['milestones_ns'], 'return', 'order'),
                (self.meter['readings'][0]['rx'], 'dbm', 'Independent reference'),
                (self.onu['readings'][1]['tx'], 'dbm', 'ONU reading'),
                (self.meter['readings'][0]['rx'], 'start_ns', 'Window'),
                (self.onu['readings'][2]['rx'], 'ns', 'instant'),
                (self.meter, 'burst_meter', 'bursts')):
            old, record[key] = record[key], None
            self.pending(reason)
            record[key] = old

    def test_power_with_uncertainty(self):
        self.onu['readings'][0]['rx']['dbm'] = '-19.100'
        self.assertFalse(self.compare()['open_items'])
        self.onu['readings'][0]['rx']['dbm'] = '-19.099'
        self.pending('Pair 1 · RX · Deviation')
        self.meter['readings'][2]['rx']['dbm'] = '-8.200'
        self.pending('Pair 3 · RX · Interval')
        self.meter['readings'][2]['tx']['dbm'] = '1.599'
        self.pending('Pair 3 · TX · Interval')

    def test_window_limits(self):
        point = self.onu['readings'][0]['tx']
        window = self.meter['readings'][0]['tx']
        for key, delta in [('start_ns', 1), ('end_ns', -1)]:
            point['ns'] = window[key] + self.meter['offset_ns'] + delta * 15
            self.assertFalse(self.compare()['open_items'])
            point['ns'] -= delta
            self.pending('Pair 1 · TX · Reading outside')

    def test_overlapping_or_reversed_windows(self):
        self.meter['readings'][1]['rx']['start_ns'] = self.meter['readings'][0]['rx']['end_ns'] + 20
        self.pending('overlap')
        self.meter['readings'][2]['tx']['end_ns'] = self.meter['readings'][2]['tx']['start_ns']
        self.pending('Pair 3 · TX · Reading outside')

    def test_window_crosses_outage(self):
        self.meter['readings'][1]['rx']['end_ns'] = self.meter['loss_ns'] - 20
        self.pending('reaches the reference loss')
        self.meter['readings'][2]['rx']['start_ns'] = (self.onu['milestones_ns']['service']
                                                         - self.meter['offset_ns'] + 15)
        self.pending('before the service is confirmed')

    def test_los_uncertainty_and_edges(self):
        self.onu['los'] = [False, None, False]
        self.pending('LOS does not match')
        self.onu['los'][1] = True
        key = 'return'
        limit = self.compare()['los_delays'][key]['maximum_ns']
        self.onu['los_limits_ns'][key] = limit
        self.assertFalse(self.compare()['open_items'])
        self.onu['los_limits_ns'][key] -= 1
        self.pending('LOS delay')
        self.onu['los_limits_ns'][key] = None
        self.pending('No evidence')
        self.meter['return_ns'] = self.onu['milestones_ns'][key] - self.meter['offset_ns'] - 14
        self.onu['los_limits_ns'][key] = limit
        self.pending('uncertain order')

    def test_simulated_reference_is_not_restart(self):
        events = {e['event']: e['ns'] for e in json.loads(self.trace)['events']}
        self.meter['return_ns'] = events['return'] - self.meter['offset_ns']
        self.pending('restart request')
        self.meter['loss_ns'] -= 11
        self.pending('injection')
        self.onu['milestones_ns']['o5'] += 1
        with self.assertRaises(ValueError):
            self.compare()

    def test_negative_shift(self):
        self.meter['offset_ns'] -= 20000
        for key in ('loss_ns', 'return_ns'):
            self.meter[key] += 20000
        for row in self.meter['readings']:
            for direction in ('rx', 'tx'):
                for key in ('start_ns', 'end_ns'):
                    row[direction][key] += 20000
        self.assertFalse(self.compare()['open_items'])
        self.meter['offset_ns'] = -optical.MAX_TIME
        with self.assertRaises(ValueError):
            self.compare()

    def test_session_and_identity(self):
        for side, index, key, value in (
                (self.onu, 2, 'epoch', self.onu['epoch']), (self.onu, 1, 'generation', self.onu['generation']+1),
                (self.onu, 0, 'phase', 'after'), (self.meter, 1, 'burst', 31),
                (self.meter, 1, 'order', 3), (self.onu, 2, 'order', False)):
            row = side['readings'][index]
            old, row[key] = row[key], value
            with self.assertRaises(ValueError):
                self.compare()
            row[key] = old
        for side in (self.onu, self.meter):
            side['readings'][1]['burst'] = side['readings'][0]['burst']
        with self.assertRaises(ValueError):
            self.compare()

    def test_incomplete_series(self):
        self.meter['readings'].pop()
        with self.assertRaises(ValueError):
            self.compare()
        self.meter['readings'].pop()
        self.onu['readings'] = self.onu['readings'][:2]
        with self.assertRaises(ValueError):
            self.compare()

    def with_meter(self):
        return optical.check(self.onu, self.meter, CRC, trace=self.trace, instrument=self.spec)

    def blocked(self, reason):
        result = self.with_meter()
        self.assertIn(reason, ' '.join(result['open_items']))
        for key in ('rx_error_max_db', 'tx_error_max_db', 'instrument'):
            self.assertNotIn(key, result)

    def test_instrument_template_and_each_omission(self):
        empty = json.loads((HERE/'instrument.json').read_bytes())
        self.assertEqual(empty, optical.blank_instrument())
        full, self.spec = self.spec, empty
        self.assertEqual(len(self.with_meter()['open_items']), 29)
        self.spec = full
        for group in (self.spec, self.spec['rx'], self.spec['tx']):
            for key in group.keys() - {'format', 'rx', 'tx'}:
                original, group[key] = group[key], None
                with self.subTest(key=key):
                    self.blocked('missing ' + key)
                group[key] = original

    def test_instrument_margins_and_privacy(self):
        self.assertNotIn('instrument', self.compare())
        self.spec.update(certificate='private', diagram='private', stop_criteria='private')
        result = self.with_meter()
        self.assertFalse(result['open_items'] or result['physical_trial'])
        self.assertNotIn('private', str(result))
        self.assertEqual(result['instrument']['rx'], dict(range_margin_db='0.4', shortest_window_ns=9980,
                         window_min_ns=9500, window_margin_ns=480))
        self.assertEqual(result['instrument']['tx'], dict(range_margin_db='0.1', shortest_window_ns=9980,
                         window_min_ns=9900, window_margin_ns=80))
        self.assertEqual(result['rx_error_max_db'], '0.4')

    def test_instrument_identity_cannot_be_mixed(self):
        for key in ('source', 'round', 'crc32', *optical.ONU_LABELS, *optical.METER_LABELS):
            previous = self.spec[key]
            self.spec[key] = {'source': 'bench', 'crc32': 'deadbeef'}.get(key, 'other')
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, 'identification differs'):
                self.with_meter()
            self.spec[key] = previous

    def test_instrument_dates_and_calendar(self):
        for day in ('2000-01-01', '2000-02-29', '2000-12-31'):
            self.spec['measured_on'] = day
            self.assertFalse(self.with_meter()['open_items'])
        for day in ('1999-12-31', '2001-01-01'):
            self.spec['measured_on'] = day
            self.blocked('validity')
        for day in ('2001-02-29', '20000601', '2000-W05-2', 1):
            self.spec['measured_on'] = day
            with self.assertRaises(ValueError):
                self.with_meter()

    def test_instrument_flags_and_attenuation(self):
        for flag in ('isolated', 'burst_meter'):
            for doc in (self.spec, self.meter):
                doc[flag] = False
                self.blocked('not confirmed: ' + flag)
                doc[flag] = True
        self.spec['attenuation_db'] = '20.000'
        self.assertFalse(self.with_meter()['open_items'])
        self.spec['attenuation_db'] = '20.001'
        self.blocked('attenuation differs')

    def test_instrument_range_includes_uncertainty(self):
        self.spec['rx'].update(min_dbm='-19.6', max_dbm='-19.2')
        self.spec['tx'].update(min_dbm='2.6', max_dbm='2.8')
        self.assertFalse(self.with_meter()['open_items'])
        for direction, key, altered in (('rx', 'min_dbm', '-19.599'), ('rx', 'max_dbm', '-19.201'),
                                        ('tx', 'min_dbm', '2.601'), ('tx', 'max_dbm', '2.799')):
            mode = self.spec[direction]
            previous, mode[key] = mode[key], altered
            self.blocked('outside the documented range')
            mode[key] = previous

    def test_instrument_minimum_uncertainties(self):
        self.spec['uncertainty_min_ns'] = 11
        self.blocked('time uncertainty')
        self.spec['uncertainty_min_ns'] = 10
        self.meter['readings'][3]['tx']['uncertainty_db'] = '0.099'
        self.blocked('TX · pair 4 · uncertainty in dB')
        self.meter['readings'][3]['tx']['uncertainty_db'] = None
        self.blocked('Independent reference')

    def test_instrument_shortest_guaranteed_interval(self):
        self.spec['rx']['window_min_ns'] = 9980
        self.assertFalse(self.with_meter()['open_items'])
        self.meter['readings'][2]['rx']['end_ns'] -= 1
        self.blocked('RX · pair 3 · guaranteed window')
        self.meter['readings'][2]['rx']['end_ns'] = None
        self.blocked('Window or instant')

    def test_invalid_instrument_metadata(self):
        for key, value in [('format', 'v2'), ('crc32', 0), ('burst_meter', 1),
                           ('uncertainty_min_ns', False), ('model', 'invalid identifier'),
                           ('attenuation_db', '-1.1'), ('tx', {}), ('rx', dict(self.spec['rx'], min_dbm='0')),
                           ('tx', dict(self.spec['tx'], window_min_ns=0)), ('extra', 'private')]:
            original, self.spec = self.spec, dict(self.spec, **{key: value})
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.with_meter()
            self.spec = original

    def test_instrument_integer_boundaries(self):
        def decimal(value):
            return ('-' if value < 0 else '') + f'{abs(value)//1000}.{abs(value)%1000:03d}'

        for direction, power, error in [('rx', -19400, 200), ('tx', 2700, 100)]:
            mode = self.spec[direction]
            values = mode.copy()
            accepted = 0
            for a, b, dt in product(range(-8, 9), repeat=3):
                mode.update(min_dbm=decimal(power-error-a), max_dbm=decimal(power+error+b),
                            window_min_ns=9980-dt)
                result = self.with_meter()
                self.assertEqual(bool(result['open_items']), min(a, b, dt) < 0)
                if result['open_items']:
                    self.assertFalse({'instrument', 'rx_error_max_db', 'tx_error_max_db'} & result.keys())
                else:
                    accepted += 1
                    row = result['instrument'][direction]
                    self.assertEqual(row['range_margin_db'], decimal(min(a, b)))
                    self.assertEqual(row['window_margin_ns'], dt)
            self.assertEqual(accepted, 729)
            mode.update(values)

    def test_instrument_before_samples(self):
        for name, missing in [(EXAMPLES/'instrument.json', 0), (HERE/'instrument.json', 29)]:
            proc = offline_cli('--instrument', name, module=optical, crc32=CRC)
            self.assertEqual(proc.returncode, int(bool(missing)), proc.stderr)
            result = json.loads(proc.stdout)
            self.assertEqual(len(result['open_items']), missing)
            self.assertEqual(result['stage'], 'sheet')
            self.assertFalse(result['physical_trial'] or result['signal_checked'])
            self.assertNotIn('instrument', result)
        for options in ([], [ONU], ['--instrument', EXAMPLES/'instrument.json', '--signal', SIGNAL]):
            proc = offline_cli(*options, module=optical, crc32=CRC)
            self.assertEqual(proc.returncode, 2)
            self.assertFalse(proc.stdout)

    def test_instrument_cli(self):
        for name, expected in [(EXAMPLES/'instrument.json', 0), (HERE/'instrument.json', 1), (EXAMPLES/'olt.json', 2)]:
            proc = offline_cli(ONU, METER, '--signal', SIGNAL, '--instrument', name, module=optical, crc32=CRC)
            self.assertEqual(proc.returncode, expected, proc.stderr)
            if expected == 2:
                self.assertFalse(proc.stdout)
            else:
                self.assertEqual('instrument' in json.loads(proc.stdout), not expected)

    def test_cli(self):
        with tempfile.TemporaryDirectory() as folder:
            local = Path(folder) / 'onu.json'
            def run(raw, expected):
                local.write_bytes(raw)
                proc = offline_cli(local, METER, '--signal', SIGNAL, module=optical, crc32=CRC)
                self.assertEqual(proc.returncode, expected, proc.stderr)
                self.assertNotIn(b'private', proc.stdout + proc.stderr)
                if expected == 2:
                    self.assertFalse(proc.stdout)
                else:
                    self.assertEqual(bool(json.loads(proc.stdout)['open_items']), bool(expected))
            run(ONU.read_bytes(), 0)
            self.onu['readings'][0]['tx']['ns'] = None
            run(json.dumps(self.onu).encode(), 1)
            run(b'{"private":0,"private":1}', 2)
            run(b'{"private":0,' + ONU.read_bytes()[1:], 2)
            run(b'x' * 65537, 2)


class ReceiveCalibration(unittest.TestCase):
    def setUp(self):
        self.data = json.loads((EXAMPLES/'rx-calibration.json').read_bytes())
        self.rows = self.data['readings']

    def test_calibration_and_holdout(self):
        result = rx.check(self.data, CRC)
        self.assertFalse(result['applied'] or result['physical_trial'] or result['open_items'])
        self.assertEqual(result['add_rx_db'], '0.5')
        self.assertEqual(result['raw_range_dbm'], ['-24.4', '-14.6'])
        self.assertEqual(result['validation'], dict(points=2, raw_error_db='0.6', corrected_error_db='0.2'))
        self.rows[-1]['onu_dbm'] = '-16.35'
        self.assertEqual(rx.check(self.data, CRC)['add_rx_db'], '0.5')
        self.rows[-1]['onu_dbm'] = '-16.349'
        result = rx.check(self.data, CRC)
        self.assertNotIn('add_rx_db', result)
        self.assertEqual(result['validation']['corrected_error_db'], '0.251')
        self.assertTrue(result['open_items'])

    def test_asymmetric_errors_and_negative_offset(self):
        self.rows[0]['uncertainty_db'] = '0.101'
        report = rx.check(self.data, CRC)
        self.assertEqual(report['add_rx_db'], '0.4995')
        self.assertEqual(report['adjustment']['corrected_error_db'], '0.2005')
        for row in self.rows:
            row['onu_dbm'], row['reference_dbm'] = row['reference_dbm'], row['onu_dbm']
        self.assertEqual(rx.check(self.data, CRC)['add_rx_db'], '-0.4995')

    def test_equal_readings_need_overlapping_intervals(self):
        self.rows[-2]['onu_dbm'] = self.rows[1]['onu_dbm']
        for reference in ('-19.201', '-18.799'):
            self.rows[-2]['reference_dbm'] = reference
            with self.assertRaisesRegex(ValueError, 'reversed or ambiguous'):
                rx.check(self.data, CRC)
        self.rows[-2]['reference_dbm'] = '-18.8'
        self.assertEqual(rx.check(self.data, CRC)['validation']['points'], 2)

    def test_reject_worse_validation_even_inside_tolerance(self):
        self.data['tolerance_db'] = '0.7'
        for row in self.rows[-2:]:
            row['onu_dbm'] = row['reference_dbm']
        report = rx.check(self.data, CRC)
        self.assertNotIn('add_rx_db', report)
        self.assertIn('increased', ' '.join(report['open_items']))

    def test_missing_observations(self):
        for section in (self.data, self.data['rx'], *self.rows):
            for key, original in section.items():
                with self.subTest(key=key), self.assertRaises(ValueError):
                    section[key] = None
                    rx.check(self.data, CRC)
                section[key] = original

    def test_reject_unqualified_samples(self):
        for obj, key, bad in (
                (self.data, 'source', 'other'), (self.data, 'isolated', False),
                (self.data, 'measured_on', '2001-01-01'), (self.data, 'crc32', '00000000'),
                (self.rows[0], 'powered', False), (self.rows[0], 'tx_inhibited', 1),
                (self.rows[0], 'tx_inhibited', False), (self.rows[0], 'los', True),
                (self.rows[0], 'uncertainty_db', '0.099'), (self.rows[1], 'ns', 21019),
                (self.rows[1], 'start_ns', 11020), (self.rows[0], 'end_ns', 10519),
                (self.rows[1], 'reference_dbm', '-25.0'), (self.rows[-1], 'onu_dbm', '-14.599'),
                (self.rows[-1], 'phase', 'adjustment'), (self.rows[-1], 'onu_dbm', '-22.5'),
                (self.rows[0], 'reference_dbm', '-27.0'), (self.rows[0], 'onu_dbm', '-28.1'),
                (self.rows[0], 'onu_dbm', '-8.0'), (self.rows[1], 'onu_dbm', 0)):
            with self.subTest(key=key, bad=bad), self.assertRaises(ValueError):
                original, obj[key] = obj[key], bad
                rx.check(self.data, CRC)
            obj[key] = original
        self.data['rx']['max_dbm'] = '0'
        self.rows[2]['reference_dbm'] = '-8.1'
        with self.assertRaises(ValueError):
            rx.check(self.data, CRC)

    def test_cli(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)/'observations.json'
            self.data['board'] = 'private'
            for status in (0, 1, 2):
                if status == 1:
                    self.data['tolerance_db'] = '0.19'
                raw = json.dumps(self.data)
                if status == 2:
                    raw = '{"board":"private",' + raw[1:]
                path.write_text(raw)
                run = offline_cli(path, module=rx, crc32=CRC)
                self.assertEqual(run.returncode, status, run.stderr)
                self.assertNotIn(b'private', run.stdout + run.stderr)
                self.assertEqual(b'add_rx_db' in run.stdout, status == 0)


if __name__ == '__main__':
    unittest.main()
