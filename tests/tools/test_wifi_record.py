"""Offline tests for the optional Wi-Fi scope and recovery record."""
from contextlib import redirect_stdout
from copy import deepcopy
from io import StringIO
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import EXAMPLES

import wifi_record as wifi


CRC = 'ad9a5e23'
RAW = (EXAMPLES/'wifi.json').read_bytes()


class WifiRecord(unittest.TestCase):
    def setUp(self):
        self.record = json.loads(RAW)

    def refuse(self, target, key, value):
        with self.subTest(key=key, value=value), patch.dict(target, {key: value}), self.assertRaises(ValueError):
            wifi.check(self.record, CRC)

    def test_templates(self):
        for modes in ([], ['ap'], ['wds'], ['ap', 'wds'], ['wds', 'ap']):
            blank = wifi.template(CRC, modes)
            self.assertEqual(blank['modes'], modes or None)
            self.assertIsNone(blank['waiver'])
            self.assertEqual(len(blank['trials']), len(modes))
            for run in blank['trials']:
                self.assertIsNone(run['resume_limit_ms'])
                self.assertTrue(all(run[k] is None for k in wifi.SETUP))
                for phase in run['phases']:
                    self.assertTrue(all(phase[k] is None for k in wifi.TIMES))
                    self.assertEqual(phase['wds'], dict.fromkeys(wifi.WDS) if run['mode'] == 'wds' else None)
            with self.assertRaises(ValueError):
                wifi.check(blank, CRC)
        for modes in (['ap', 'ap'], ['sta'], [[]], 'ap', None):
            with self.assertRaises(ValueError):
                wifi.template(CRC, modes)

    def test_scope(self):
        for code in wifi.EXCLUSIONS:
            data = dict(wifi.template(CRC, []), modes=[], waiver=code)
            result = wifi.check(data, CRC)
            self.assertEqual(result['waiver'], code)
            self.assertFalse(result['trials'] or result['physical_trial'])
            self.refuse(self.record, 'waiver', code)
        self.record = dict(data, waiver=None)
        for invalid in (None, '', True, 'untested'):
            self.refuse(self.record, 'waiver', invalid)

    def test_binding(self):
        for key, bad in [('source', 'qemu'), ('format', 'v2'), ('crc32', '21d1b9a0'),
                         ('modes', None), ('modes', ['ap']), ('modes', ['ap', 'ap']),
                         ('modes', ['wds', 'ap']), ('trials', []), ('trials', None),
                         ('trials', self.record['trials'][::-1])]:
            self.refuse(self.record, key, bad)
        for run in self.record['trials']:
            for phases in (None, {}, run['phases'][:2], run['phases'][::-1], [run['phases'][0]]*3):
                self.refuse(run, 'phases', phases)

    def test_independent_modes(self):
        previous = deepcopy(self.record)
        for run in self.record['trials']:
            mode = run['mode']
            data = dict(self.record, source='bench', modes=[mode], trials=[run])
            out = wifi.check(data, CRC)
            self.assertEqual(out['trials'][0]['mode'], mode)
            self.assertFalse(out['physical_trial'])
        self.assertEqual(self.record, previous)

    def test_setup(self):
        for run in self.record['trials']:
            for key in wifi.SETUP:
                for bad in (False, None, 1):
                    self.refuse(run, key, bad)

    def test_topology(self):
        for run in self.record['trials']:
            for p in run['phases']:
                for value in (not p['active_lans'], 1-p['active_lans'], 2, None):
                    self.refuse(p, 'active_lans', value)
                for value in (True, 0, 2, None):
                    self.refuse(p, 'dhcp_sources', value)
                for key in ('external_dhcp', 'dns'):
                    for value in (1, None, False):
                        self.refuse(p, key, value)
                if run['mode'] == 'wds':
                    self.refuse(p, 'wds', None)
                    for key in wifi.WDS:
                        for value in (1, None, False):
                            self.refuse(p['wds'], key, value)
                else:
                    self.refuse(p, 'wds', dict.fromkeys(wifi.WDS, True))

    def test_clock(self):
        for run in self.record['trials']:
            first = run['phases'][0]
            for key in wifi.TIMES[:2]:
                self.refuse(first, key, 0)
            for i, p in enumerate(run['phases']):
                for key in wifi.TIMES if i else wifi.TIMES[2:]:
                    for value in (None, -1, True, 1.5, 1 << 64):
                        self.refuse(p, key, value)
                self.refuse(p, 'dhcp_ms', p['association_ms']-1)
                self.refuse(p, 'traffic_ms', p['dhcp_ms']-1)
                if i:
                    self.refuse(p, 'outage_ms', run['phases'][i-1]['traffic_ms'])
                    self.refuse(p, 'return_ms', p['outage_ms'])
                    self.refuse(p, 'association_ms', p['return_ms']-1)

    def test_recovery_limit(self):
        for run, expected in zip(self.record['trials'], ([1500, 2200], [2150, 2850]), strict=True):
            for limit in (None, max(expected)):
                with patch.dict(run, resume_limit_ms=limit):
                    result = wifi.check_run(run, run['mode'])
                    phases = result['phases'][1:]
                    self.assertEqual([p['resumption_ms'] for p in phases], expected)
                    self.assertEqual([p['interruption_ms'] for p in phases], [2000, 3000])
            for limit in (0, True, 1.5, max(expected)-1):
                self.refuse(run, 'resume_limit_ms', limit)

    def test_client_traffic(self):
        for run in self.record['trials']:
            for phase in run['phases']:
                for d in wifi.DIRECTIONS:
                    for key in ('sent', 'received'):
                        for n in (None, -1, 0, 1 << 64, True, 1.0):
                            self.refuse(phase[d], key, n)
                    self.refuse(phase[d], 'received', phase[d]['sent']+1)
        output = wifi.parse(RAW, CRC)
        self.assertEqual(output['trials'][1]['phases'][2]['upstream'], dict(received=62, lost=2))

    def test_strict_schema(self):
        run = self.record['trials'][1]
        phase = run['phases'][2]
        for node in (self.record, run, phase, phase['wds'], phase['downstream']):
            self.refuse(node, 'ssid', 'PRIVATE')
            for key in list(node):
                with patch.dict(node), self.assertRaises(ValueError):
                    del node[key]
                    wifi.check(self.record, CRC)
        for raw in (b'PRIVATE', b'\xff', b'['*2000, RAW.replace(b'"dns": true', b'"dns": true, "dns": false')):
            with self.assertRaisesRegex(ValueError, '^Invalid JSON or repeated field$'):
                wifi.parse(raw, CRC)

    def test_cli(self):
        def invoke(*argv):
            stream = StringIO()
            with patch('sys.argv', ['wifi_record.py', *argv]), redirect_stdout(stream):
                wifi.main()
            return json.loads(stream.getvalue())

        with TemporaryDirectory() as tmp, patch.object(wifi.offline, 'report', return_value={'crc32': CRC}):
            path = Path(tmp)/'PRIVATE.json'
            self.assertEqual(invoke('--model', 'wds'), wifi.template(CRC, ['wds']))
            path.write_bytes(RAW)
            self.assertEqual(invoke('--record', str(path)), wifi.parse(RAW, CRC))
            for raw in (b'PRIVATE', RAW.replace(b'"wds"', b'"PRIVATE"'), b'X'*65537):
                path.write_bytes(raw)
                with self.assertRaises(SystemExit) as exc:
                    invoke('--record', str(path))
                self.assertNotIn('PRIVATE', str(exc.exception))


if __name__ == '__main__':
    unittest.main()
