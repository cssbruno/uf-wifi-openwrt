"""Synthetic inputs only. No GPIO, I2C adapter, or live device tree."""
from copy import deepcopy
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, offline_cli, requires_dtb
import image
import wiring

HERE = GPON
TEMPLATE = HERE/'transceiver-map.json'
CRC = 'ad9a5e23'
DTB = image.BOARD
RESERVED = [0, 1, 2, 3, 4, 8, 9]


def synthetic():
    data = wiring.empty(CRC)
    # Exercise both permutations of unknown roles without documenting any
    # of these assignments as a board observation.
    unused = iter(sorted(set(RESERVED) - set(wiring.SCRIPT.values())))
    for source in wiring.SOURCES:
        layer = data[source]
        layer.update(reference='fiction-'+source, board_revision='test', part_revision='example',
                     marking='simulated')
        layer['i2c'].update(port=0, address=0x55, reference_hz=102400, bus_hz=100,
                            readings_without_effect=True)
        if source == 'measured':
            layer['signals'] = deepcopy(data['documented']['signals'])
            continue
        for role, row in layer['signals'].items():
            row.update(pin=wiring.SCRIPT[role] if role in wiring.SCRIPT else next(unused),
                       source='start-'+role, target='end-'+role, reset_level='high', exclusive=True)
            if role not in wiring.BUS:
                row['active'] = 'low'
            if role in wiring.FEEDBACK:
                row['independent'] = True
    return data


class Wiring(unittest.TestCase):
    def setUp(self):
        self.tree = DTB.read_bytes() if DTB.is_file() else None
        if self.tree is None:
            # Map validation only needs the list of reserved pins.
            software = patch.object(wiring, 'software', return_value={'dtb_reservations': RESERVED})
            software.start()
            self.addCleanup(software.stop)
        self.record = synthetic()
        self.view = self.record['measured']
        self.pins = self.view['signals']

    def check(self):
        result = wiring.check(self.record, CRC, self.tree)
        self.assertFalse(result['physical_trial'])
        self.assertNotIn('fiction-', json.dumps(result))
        return result

    def conflict(self, reason):
        result = self.check()
        self.assertTrue(result['pending'])
        self.assertIn(reason, ' '.join(result['measured']['conflicts']))

    def test_passive_template(self):
        data = json.loads(TEMPLATE.read_bytes(), object_pairs_hook=wiring.offline.unique)
        self.assertEqual(data, wiring.empty(CRC))
        result = wiring.check(data, CRC, self.tree)
        self.assertTrue(result['pending'])
        self.assertFalse(result['differences'])
        for name in wiring.SOURCES:
            self.assertFalse(result[name]['conflicts'])
            self.assertEqual(set(result[name]['absences']), {name, 'i2c', *wiring.SIGNALS})

    @requires_dtb
    def test_passive_software(self):
        result = wiring.check(wiring.empty(CRC), CRC, self.tree)
        self.assertFalse(result['software']['pinctrl_checked'])
        self.assertEqual(result['software']['dtb_reservations'], RESERVED)
        self.assertEqual(result['software']['active_i2c_masters'], 0)
        self.assertEqual(result['software']['outside_map'], {'rtl8290_enable': 30})

    def test_synthetic_match_does_not_infer_order(self):
        for pair in (wiring.BUS, wiring.FEEDBACK):
            self.assertFalse(self.check()['pending'])
            for name in wiring.SOURCES:
                a, b = (self.record[name]['signals'][k] for k in pair)
                a['pin'], b['pin'] = b['pin'], a['pin']
            self.assertFalse(self.check()['pending'])

    def test_each_unknown(self):
        for source in wiring.SOURCES:
            for group, row in [('i2c', self.record[source]['i2c']), *self.record[source]['signals'].items()]:
                for key in row:
                    old, row[key] = row[key], None
                    result = self.check()
                    self.assertTrue(result['pending'])
                    self.assertEqual(result[source]['absences'], {group: [key]})
                    self.assertFalse(result['differences'])
                    row[key] = old

    def test_signal_mismatch(self):
        self.view['marking'] = 'alternative'
        self.view['reference'] = self.record['documented']['reference']
        self.pins['interrupt']['active'] = 'high'
        self.pins['scl']['reset_level'] = 'high_impedance'
        self.pins['sda']['target'] = 'other'
        self.assertEqual(set(self.check()['differences']), {
            'marking', 'reference', 'signals.interrupt.active', 'signals.scl.reset_level',
            'signals.sda.target'})

    def test_aliases_and_reserved_lines(self):
        self.pins['txdis']['pin'] = 40
        self.conflict('radio reset')
        self.conflict('outside the optical reservations')
        self.conflict('differs from the parameter')
        self.pins['txpwr']['pin'] = self.pins['sda']['pin']
        self.conflict('already used')
        self.conflict('i2c0 group')

    def test_feedback(self):
        for role in wiring.FEEDBACK:
            row = self.pins[role]
            row['independent'] = False
            self.conflict('independent')
            row['independent'] = True
            old = row['source']
            row['source'] = self.pins['txdis']['target']
            self.conflict('same point')
            row['source'] = old
        for role in wiring.FEEDBACK:
            self.pins[role]['source'] = self.pins['txdis']['target']
        self.conflict('same electrical source')
        self.pins['scl']['exclusive'] = False
        self.conflict('exclusive')

    def test_divider_and_route(self):
        channel = self.view['i2c']
        for key, value, problem in [('port', 1, 'route'), ('address', 0x54, 'address'),
                                    ('reference_hz', 102500, 'divider'),
                                    ('reference_hz', 102399, 'divider'),
                                    ('reference_hz', 1, 'divider'),
                                    ('readings_without_effect', False, 'without_effect')]:
            old, channel[key] = channel[key], value
            self.conflict(problem)
            channel[key] = old

    def test_unknown_schema_or_incorrect_types(self):
        for row, key, bad in [(self.record, 'crc32', '11111111'), (self.view, 'reference', '../foo'),
                              (self.view['i2c'], 'bus_hz', 0), (self.view['i2c'], 'port', False),
                              (self.pins['sda'], 'pin', True), (self.pins['sda'], 'pin', 96),
                              (self.pins['scl'], 'exclusive', 1), (self.pins['txdis'], 'active', 'automatic')]:
            old, row[key] = row[key], bad
            with self.assertRaises(ValueError):
                self.check()
            row[key] = old
        self.pins['scl']['active'] = 'high'
        with self.assertRaises(ValueError):
            self.check()

    @requires_dtb
    def test_reference_sources(self):
        with self.assertRaises(ValueError):
            wiring.software(self.tree, b'unrelated')
        with self.assertRaises(ValueError):
            wiring.software(self.tree.replace(b'ubnt,uf-wifi', b'ubnt,uf-wifx'))

    @requires_dtb
    def test_local_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'map.json'
            for value, code in [(self.record, 0), (wiring.empty(CRC), 1),
                                (dict(self.record, crc32='bad'), 2), ({'private': True}, 2)]:
                path.write_text(json.dumps(value))
                result = offline_cli(path, module=wiring)
                self.assertEqual(result.returncode, code)
                self.assertNotIn(b'private', result.stderr + result.stdout)
                if code != 2:
                    self.assertFalse(json.loads(result.stdout)['physical_trial'])


if __name__ == '__main__':
    unittest.main()
