"""Synthetic inputs only. No GPIO, I2C adapter, or live device tree."""
from copy import deepcopy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import wiring

HERE = Path(__file__).resolve().parent
TEMPLATE = HERE/'mapa-transceptor.json'
CRC = '21d1b9a1'
TREE = (HERE.parent/'UF-WIFI.dtb').read_bytes()


def synthetic():
    data = wiring.empty(CRC)
    # Exercise both permutations of unknown roles without documenting any
    # of these assignments as a board observation.
    unused = iter(sorted(set(wiring.software(TREE)['reservas_dtb']) - set(wiring.SCRIPT.values())))
    for source in wiring.SOURCES:
        layer = data[source]
        layer.update(referencia='ficcao-'+source, revisao_placa='teste', revisao_peca='exemplo',
                     marcacao='simulada')
        layer['i2c'].update(porta=0, endereco=0x55, referencia_hz=102400, barramento_hz=100,
                            leituras_sem_efeito=True)
        if source == 'medido':
            layer['sinais'] = deepcopy(data['documentado']['sinais'])
            continue
        for role, row in layer['sinais'].items():
            row.update(pino=wiring.SCRIPT[role] if role in wiring.SCRIPT else next(unused),
                       origem='inicio-'+role, destino='fim-'+role, nivel_reset='alto', exclusivo=True)
            if role not in wiring.BUS:
                row['ativo'] = 'baixo'
            if role in wiring.FEEDBACK:
                row['independente'] = True
    return data


class Wiring(unittest.TestCase):
    def setUp(self):
        self.record = synthetic()
        self.view = self.record['medido']
        self.pins = self.view['sinais']

    def check(self):
        result = wiring.check(self.record, CRC, TREE)
        self.assertFalse(result['ensaio_fisico'])
        self.assertNotIn('ficcao-', json.dumps(result))
        return result

    def conflict(self, reason):
        result = self.check()
        self.assertTrue(result['pendente'])
        self.assertIn(reason, ' '.join(result['medido']['conflitos']))

    def test_passive_template(self):
        data = json.loads(TEMPLATE.read_bytes(), object_pairs_hook=wiring.offline.unique)
        self.assertEqual(data, wiring.empty(CRC))
        result = wiring.check(data, CRC, TREE)
        self.assertTrue(result['pendente'])
        self.assertFalse(result['software']['pinctrl_conferido'])
        self.assertEqual(result['software']['reservas_dtb'], [0, 1, 2, 3, 4, 8, 9])
        self.assertEqual(result['software']['mestres_i2c_ativos'], 0)
        self.assertFalse(result['divergencias'])
        for name in wiring.SOURCES:
            self.assertFalse(result[name]['conflitos'])
            self.assertEqual(set(result[name]['ausencias']), {name, 'i2c', *wiring.SIGNALS})

    def test_synthetic_match_does_not_infer_order(self):
        for pair in (wiring.BUS, wiring.FEEDBACK):
            self.assertFalse(self.check()['pendente'])
            for name in wiring.SOURCES:
                a, b = (self.record[name]['sinais'][k] for k in pair)
                a['pino'], b['pino'] = b['pino'], a['pino']
            self.assertFalse(self.check()['pendente'])

    def test_each_unknown(self):
        for source in wiring.SOURCES:
            for group, row in [('i2c', self.record[source]['i2c']), *self.record[source]['sinais'].items()]:
                for key in row:
                    old, row[key] = row[key], None
                    result = self.check()
                    self.assertTrue(result['pendente'])
                    self.assertEqual(result[source]['ausencias'], {group: [key]})
                    self.assertFalse(result['divergencias'])
                    row[key] = old

    def test_signal_mismatch(self):
        self.view['marcacao'] = 'alternativa'
        self.view['referencia'] = self.record['documentado']['referencia']
        self.pins['interrupcao']['ativo'] = 'alto'
        self.pins['scl']['nivel_reset'] = 'alta_impedancia'
        self.pins['sda']['destino'] = 'outro'
        self.assertEqual(set(self.check()['divergencias']), {
            'marcacao', 'referencia', 'sinais.interrupcao.ativo', 'sinais.scl.nivel_reset',
            'sinais.sda.destino'})

    def test_aliases_and_reserved_lines(self):
        self.pins['txdis']['pino'] = 40
        self.conflict('reset do rádio')
        self.conflict('fora das reservas')
        self.conflict('diverge do parâmetro')
        self.pins['txpwr']['pino'] = self.pins['sda']['pino']
        self.conflict('já usado')
        self.conflict('grupo i2c0')

    def test_feedback(self):
        for role in wiring.FEEDBACK:
            row = self.pins[role]
            row['independente'] = False
            self.conflict('independente')
            row['independente'] = True
            row['origem'] = self.pins['txdis']['destino']
            self.conflict('mesmo ponto')
        self.conflict('mesma origem')
        self.pins['scl']['exclusivo'] = False
        self.conflict('exclusivo')

    def test_divider_and_route(self):
        channel = self.view['i2c']
        for key, value, problem in [('porta', 1, 'rota'), ('endereco', 0x54, 'endereço'),
                                    ('referencia_hz', 102500, 'divisor'),
                                    ('referencia_hz', 102399, 'divisor'),
                                    ('referencia_hz', 1, 'divisor'),
                                    ('leituras_sem_efeito', False, 'sem_efeito')]:
            old, channel[key] = channel[key], value
            self.conflict(problem)
            channel[key] = old

    def test_unknown_schema_or_incorrect_types(self):
        for row, key, bad in [(self.record, 'crc32', '11111111'), (self.view, 'referencia', '../foo'),
                              (self.view['i2c'], 'barramento_hz', 0), (self.view['i2c'], 'porta', False),
                              (self.pins['sda'], 'pino', True), (self.pins['sda'], 'pino', 96),
                              (self.pins['scl'], 'exclusivo', 1), (self.pins['txdis'], 'ativo', 'automatico')]:
            old, row[key] = row[key], bad
            with self.assertRaises(ValueError):
                self.check()
            row[key] = old
        self.pins['scl']['ativo'] = 'alto'
        with self.assertRaises(ValueError):
            self.check()

    def test_reference_sources(self):
        with self.assertRaises(ValueError):
            wiring.software(TREE, b'unrelated')
        with self.assertRaises(ValueError):
            wiring.software(TREE.replace(b'ubnt,uf-wifi', b'ubnt,uf-wifx'))

    def test_local_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'mapa.json'
            for value, code in [(self.record, 0), (wiring.empty(CRC), 1), ({'privado': True}, 2)]:
                path.write_text(json.dumps(value))
                result = subprocess.run([sys.executable, '-B', wiring.__file__, path], capture_output=True)
                self.assertEqual(result.returncode, code)
                self.assertNotIn(b'privado', result.stderr + result.stdout)
                if code != 2:
                    self.assertFalse(json.loads(result.stdout)['ensaio_fisico'])


if __name__ == '__main__':
    unittest.main()
