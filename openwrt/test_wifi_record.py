"""Offline tests for the optional Wi-Fi scope and recovery record."""
from contextlib import redirect_stdout
from copy import deepcopy
from io import StringIO
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import wifi_record as wifi


CRC = '21d1b9a1'
RAW = Path(__file__).with_name('gpon').joinpath('exemplo-wifi.json').read_bytes()


class WifiRecord(unittest.TestCase):
    def setUp(self):
        self.record = json.loads(RAW)

    def refuse(self, target, key, value):
        with self.subTest(key=key, value=value), patch.dict(target, {key: value}), self.assertRaises(ValueError):
            wifi.check(self.record, CRC)

    def test_templates(self):
        for modes in ([], ['ap'], ['wds'], ['ap', 'wds'], ['wds', 'ap']):
            blank = wifi.template(CRC, modes)
            self.assertEqual(blank['modos'], modes or None)
            self.assertIsNone(blank['dispensa'])
            self.assertEqual(len(blank['ensaios']), len(modes))
            for run in blank['ensaios']:
                self.assertIsNone(run['limite_retomada_ms'])
                self.assertTrue(all(run[k] is None for k in wifi.SETUP))
                for phase in run['fases']:
                    self.assertTrue(all(phase[k] is None for k in wifi.TIMES))
                    self.assertEqual(phase['wds'], dict.fromkeys(wifi.WDS) if run['modo'] == 'wds' else None)
            with self.assertRaises(ValueError):
                wifi.check(blank, CRC)
        for modes in (['ap', 'ap'], ['sta'], [[]], 'ap', None):
            with self.assertRaises(ValueError):
                wifi.template(CRC, modes)

    def test_scope(self):
        for code in wifi.EXCLUSIONS:
            data = dict(wifi.template(CRC, []), modos=[], dispensa=code)
            result = wifi.check(data, CRC)
            self.assertEqual(result['dispensa'], code)
            self.assertFalse(result['ensaios'] or result['ensaio_fisico'])
            self.refuse(self.record, 'dispensa', code)
        self.record = dict(data, dispensa=None)
        for invalid in (None, '', True, 'sem_teste'):
            self.refuse(self.record, 'dispensa', invalid)

    def test_binding(self):
        for key, bad in [('origem', 'qemu'), ('formato', 'v2'), ('crc32', '21d1b9a0'),
                         ('modos', None), ('modos', ['ap']), ('modos', ['ap', 'ap']),
                         ('modos', ['wds', 'ap']), ('ensaios', []), ('ensaios', None),
                         ('ensaios', self.record['ensaios'][::-1])]:
            self.refuse(self.record, key, bad)
        for run in self.record['ensaios']:
            for phases in (None, {}, run['fases'][:2], run['fases'][::-1], [run['fases'][0]]*3):
                self.refuse(run, 'fases', phases)

    def test_independent_modes(self):
        previous = deepcopy(self.record)
        for run in self.record['ensaios']:
            mode = run['modo']
            data = dict(self.record, origem='bancada', modos=[mode], ensaios=[run])
            out = wifi.check(data, CRC)
            self.assertEqual(out['ensaios'][0]['modo'], mode)
            self.assertFalse(out['ensaio_fisico'])
        self.assertEqual(self.record, previous)

    def test_setup(self):
        for run in self.record['ensaios']:
            for key in wifi.SETUP:
                for bad in (False, None, 1):
                    self.refuse(run, key, bad)

    def test_topology(self):
        for run in self.record['ensaios']:
            for p in run['fases']:
                for value in (not p['lans_ativas'], 1-p['lans_ativas'], 2, None):
                    self.refuse(p, 'lans_ativas', value)
                for value in (True, 0, 2, None):
                    self.refuse(p, 'fontes_dhcp', value)
                for key in ('dhcp_externo', 'dns'):
                    for value in (1, None, False):
                        self.refuse(p, key, value)
                if run['modo'] == 'wds':
                    self.refuse(p, 'wds', None)
                    for key in wifi.WDS:
                        for value in (1, None, False):
                            self.refuse(p['wds'], key, value)
                else:
                    self.refuse(p, 'wds', dict.fromkeys(wifi.WDS, True))

    def test_clock(self):
        for run in self.record['ensaios']:
            first = run['fases'][0]
            for key in wifi.TIMES[:2]:
                self.refuse(first, key, 0)
            for i, p in enumerate(run['fases']):
                for key in wifi.TIMES if i else wifi.TIMES[2:]:
                    for value in (None, -1, True, 1.5, 1 << 64):
                        self.refuse(p, key, value)
                self.refuse(p, 'dhcp_ms', p['associacao_ms']-1)
                self.refuse(p, 'trafego_ms', p['dhcp_ms']-1)
                if i:
                    self.refuse(p, 'queda_ms', run['fases'][i-1]['trafego_ms'])
                    self.refuse(p, 'retorno_ms', p['queda_ms'])
                    self.refuse(p, 'associacao_ms', p['retorno_ms']-1)

    def test_recovery_limit(self):
        for run, expected in zip(self.record['ensaios'], ([1500, 2200], [2150, 2850]), strict=True):
            for limit in (None, max(expected)):
                with patch.dict(run, limite_retomada_ms=limit):
                    result = wifi.check_run(run, run['modo'])
                    phases = result['fases'][1:]
                    self.assertEqual([p['retomada_ms'] for p in phases], expected)
                    self.assertEqual([p['interrupcao_ms'] for p in phases], [2000, 3000])
            for limit in (0, True, 1.5, max(expected)-1):
                self.refuse(run, 'limite_retomada_ms', limit)

    def test_client_traffic(self):
        for run in self.record['ensaios']:
            for phase in run['fases']:
                for d in wifi.DIRECTIONS:
                    for key in ('enviados', 'recebidos'):
                        for n in (None, -1, 0, 1 << 64, True, 1.0):
                            self.refuse(phase[d], key, n)
                    self.refuse(phase[d], 'recebidos', phase[d]['enviados']+1)
        output = wifi.parse(RAW, CRC)
        self.assertEqual(output['ensaios'][1]['fases'][2]['subida'], dict(recebidos=62, perdidos=2))

    def test_strict_schema(self):
        run = self.record['ensaios'][1]
        phase = run['fases'][2]
        for node in (self.record, run, phase, phase['wds'], phase['descida']):
            self.refuse(node, 'ssid', 'PRIVATE')
            for key in list(node):
                with patch.dict(node), self.assertRaises(ValueError):
                    del node[key]
                    wifi.check(self.record, CRC)
        for raw in (b'PRIVATE', b'\xff', b'['*2000, RAW.replace(b'"dns": true', b'"dns": true, "dns": false')):
            with self.assertRaisesRegex(ValueError, '^JSON inválido ou com campo repetido$'):
                wifi.parse(raw, CRC)

    def test_cli(self):
        def invoke(*argv):
            stream = StringIO()
            with patch('sys.argv', ['wifi_record.py', *argv]), redirect_stdout(stream):
                wifi.main()
            return json.loads(stream.getvalue())

        with TemporaryDirectory() as tmp, patch.object(wifi.offline, 'report', return_value={'crc32': CRC}):
            path = Path(tmp)/'PRIVATE.json'
            self.assertEqual(invoke('--modelo', 'wds'), wifi.template(CRC, ['wds']))
            path.write_bytes(RAW)
            self.assertEqual(invoke('--registro', str(path)), wifi.parse(RAW, CRC))
            for raw in (b'PRIVATE', RAW.replace(b'"wds"', b'"PRIVATE"'), b'X'*65537):
                path.write_bytes(raw)
                with self.assertRaises(SystemExit) as exc:
                    invoke('--registro', str(path))
                self.assertNotIn('PRIVATE', str(exc.exception))


if __name__ == '__main__':
    unittest.main()
