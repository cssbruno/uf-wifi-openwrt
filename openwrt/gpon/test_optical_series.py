"""Exercise the local time and power comparison using fictional readings."""
from itertools import product
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import optical_series as optical
import rx_calibration as rx
import signal_history

HERE = Path(__file__).resolve().parent
CRC = '21d1b9a1'
SIGNAL = HERE.parent / f'SINAL-{CRC}.json'
ONU = HERE / 'exemplo-serie-onu.json'
METER = HERE / 'exemplo-serie-medidor.json'


class OpticalSeries(unittest.TestCase):
    def setUp(self):
        self.trace = SIGNAL.read_bytes()
        self.onu = json.loads(ONU.read_bytes())
        self.meter = json.loads(METER.read_bytes())
        self.spec = json.loads((HERE/'exemplo-instrumento.json').read_bytes())

    def compare(self):
        return optical.check(self.onu, self.meter, CRC, trace=self.trace)

    def pending(self, fragment):
        result = self.compare()
        self.assertIn(fragment, ' '.join(result['pendencias']))
        self.assertNotIn('rx_erro_max_db', result)
        self.assertNotIn('tx_erro_max_db', result)

    def test_same_run(self):
        report = signal_history.verify(self.trace, CRC,
            traffic=(HERE.parent/f'SINAL-TRAFEGO-{CRC}.json').read_bytes(),
            series=(HERE.parent/f'SINAL-RETOMADAS-{CRC}.zip').read_bytes())
        self.assertTrue(report['serie_conferida'])
        self.assertFalse(report['console_conferido'])
        result = self.compare()
        self.assertEqual(result['pendencias'], [])
        self.assertTrue(result['sinal_conferido'])
        self.assertFalse(result['ensaio_fisico'])
        self.assertEqual(result['leituras'], dict(antes=2, depois=2))
        self.assertEqual(result['rx_erro_max_db'], '0.4')
        self.assertEqual(result['tx_erro_max_db'], '0.3')
        self.assertNotIn('rodada', result)
        for key in ('perda', 'retorno'):
            delay = result['atrasos_los'][key]
            self.assertGreaterEqual(delay['minimo_ns'], 0)
            self.assertEqual(delay['maximo_ns'] - delay['minimo_ns'], 30)

    def test_no_cross_run(self):
        for key, value in [('rodada', 'outra'), ('origem', 'bancada'), ('crc32', '00000000')]:
            other = dict(self.meter, **{key: value})
            with self.assertRaises(ValueError):
                optical.check(self.onu, other, CRC, trace=self.trace)
        with self.assertRaises(ValueError):
            optical.check(self.onu, self.meter, CRC)
        self.trace += b'\n'
        with self.assertRaises(ValueError):
            self.compare()

    def test_independent_input_never_proves_bench_test(self):
        self.meter['origem'] = self.onu['origem'] = 'bancada'
        with self.assertRaises(ValueError):
            self.compare()
        self.onu['sinal_sha256'] = self.trace = None
        result = self.compare()
        self.assertEqual(result['pendencias'], [])
        self.assertFalse(result['sinal_conferido'] or result['ensaio_fisico'])
        self.onu['crc32'] = self.meter['crc32'] = '00000000'
        self.pending('Versão')

    def test_malformed_values(self):
        for record, key, bad in [
                (self.meter, 'deslocamento_ns', True), (self.meter, 'isolada', 1),
                (self.onu, 'los', [0, 1, 0]), (self.onu, 'incerteza_ns', -1),
                (self.meter, 'ponto', '../../privado'), (self.onu, 'epoch', 2**64),
                (self.onu, 'leituras', self.onu['leituras'] * 17),
                (self.onu['leituras'][0]['tx'], 'dbm', 1.2),
                (self.meter['leituras'][0]['rx'], 'incerteza_db', '-0.001'),
                (self.onu['leituras'][0], 'ordem', True),
                (self.onu['leituras'][0]['rx'], 'ns', 1 << 63)]:
            with self.subTest(key=key):
                old, record[key] = record[key], bad
                with self.assertRaises(ValueError):
                    self.compare()
                record[key] = old

    def test_partial_identification(self):
        for item, key in ((self.onu, 'placa'), (self.onu, 'calibracao'), (self.onu, 'transceptor'),
                          (self.meter, 'instrumento'), (self.meter, 'olt'), (self.meter, 'ponto'),
                          (self.meter, 'retorno_bancada')):
            old, item[key] = item[key], None
            self.pending(key)
            item[key] = old
        self.meter['isolada'] = False
        self.pending('Isolamento')

    def test_unknowns_are_not_zero(self):
        for record, key, reason in (
                (self.onu, 'incerteza_ns', 'Relógios'), (self.meter, 'deslocamento_ns', 'Relógios'),
                (self.meter, 'incerteza_ns', 'Relógios'), (self.meter, 'atenuacao_db', 'Atenuação'),
                (self.meter, 'perda_ns', 'Sem evidência'), (self.onu['marcos_ns'], 'retorno', 'Ordem'),
                (self.meter['leituras'][0]['rx'], 'dbm', 'referência independente'),
                (self.onu['leituras'][1]['tx'], 'dbm', 'leitura da ONU'),
                (self.meter['leituras'][0]['rx'], 'inicio_ns', 'Janela'),
                (self.onu['leituras'][2]['rx'], 'ns', 'instante'),
                (self.meter, 'medidor_rajadas', 'rajadas')):
            old, record[key] = record[key], None
            self.pending(reason)
            record[key] = old

    def test_power_with_uncertainty(self):
        self.onu['leituras'][0]['rx']['dbm'] = '-19.100'
        self.assertFalse(self.compare()['pendencias'])
        self.onu['leituras'][0]['rx']['dbm'] = '-19.099'
        self.pending('Par 1 · RX · Desvio')
        self.meter['leituras'][2]['rx']['dbm'] = '-8.200'
        self.pending('Par 3 · RX · Intervalo')
        self.meter['leituras'][2]['tx']['dbm'] = '1.599'
        self.pending('Par 3 · TX · Intervalo')

    def test_window_limits(self):
        point = self.onu['leituras'][0]['tx']
        window = self.meter['leituras'][0]['tx']
        for key, delta in [('inicio_ns', 1), ('fim_ns', -1)]:
            point['ns'] = window[key] + self.meter['deslocamento_ns'] + delta * 15
            self.assertFalse(self.compare()['pendencias'])
            point['ns'] -= delta
            self.pending('Par 1 · TX · Leitura fora')

    def test_overlapping_or_reversed_windows(self):
        self.meter['leituras'][1]['rx']['inicio_ns'] = self.meter['leituras'][0]['rx']['fim_ns'] + 20
        self.pending('sobrepostas')
        self.meter['leituras'][2]['tx']['fim_ns'] = self.meter['leituras'][2]['tx']['inicio_ns']
        self.pending('Par 3 · TX · Leitura fora')

    def test_window_crosses_outage(self):
        self.meter['leituras'][1]['rx']['fim_ns'] = self.meter['perda_ns'] - 20
        self.pending('alcança a perda')
        self.meter['leituras'][2]['rx']['inicio_ns'] = (self.onu['marcos_ns']['servico']
                                                         - self.meter['deslocamento_ns'] + 15)
        self.pending('antes de confirmar o serviço')

    def test_los_uncertainty_and_edges(self):
        self.onu['los'] = [False, None, False]
        self.pending('LOS incompatível')
        self.onu['los'][1] = True
        key = 'retorno'
        limit = self.compare()['atrasos_los'][key]['maximo_ns']
        self.onu['limites_los_ns'][key] = limit
        self.assertFalse(self.compare()['pendencias'])
        self.onu['limites_los_ns'][key] -= 1
        self.pending('Atraso de LOS')
        self.onu['limites_los_ns'][key] = None
        self.pending('Sem evidência')
        self.meter['retorno_ns'] = self.onu['marcos_ns'][key] - self.meter['deslocamento_ns'] - 14
        self.onu['limites_los_ns'][key] = limit
        self.pending('ordem incerta')

    def test_simulated_reference_is_not_restart(self):
        events = {e['evento']: e['ns'] for e in json.loads(self.trace)['eventos']}
        self.meter['retorno_ns'] = events['return'] - self.meter['deslocamento_ns']
        self.pending('pedido de reinício')
        self.meter['perda_ns'] -= 11
        self.pending('injeção')
        self.onu['marcos_ns']['o5'] += 1
        with self.assertRaises(ValueError):
            self.compare()

    def test_negative_shift(self):
        self.meter['deslocamento_ns'] -= 20000
        for key in ('perda_ns', 'retorno_ns'):
            self.meter[key] += 20000
        for row in self.meter['leituras']:
            for direction in ('rx', 'tx'):
                for key in ('inicio_ns', 'fim_ns'):
                    row[direction][key] += 20000
        self.assertFalse(self.compare()['pendencias'])
        self.meter['deslocamento_ns'] = -optical.MAX_TIME
        with self.assertRaises(ValueError):
            self.compare()

    def test_session_and_identity(self):
        for side, index, key, value in (
                (self.onu, 2, 'epoch', self.onu['epoch']), (self.onu, 1, 'geracao', self.onu['geracao']+1),
                (self.onu, 0, 'fase', 'depois'), (self.meter, 1, 'rajada', 31),
                (self.meter, 1, 'ordem', 3), (self.onu, 2, 'ordem', False)):
            row = side['leituras'][index]
            old, row[key] = row[key], value
            with self.assertRaises(ValueError):
                self.compare()
            row[key] = old
        for side in (self.onu, self.meter):
            side['leituras'][1]['rajada'] = side['leituras'][0]['rajada']
        with self.assertRaises(ValueError):
            self.compare()

    def test_incomplete_series(self):
        self.meter['leituras'].pop()
        with self.assertRaises(ValueError):
            self.compare()
        self.meter['leituras'].pop()
        self.onu['leituras'] = self.onu['leituras'][:2]
        with self.assertRaises(ValueError):
            self.compare()

    def with_meter(self):
        return optical.check(self.onu, self.meter, CRC, trace=self.trace, instrument=self.spec)

    def blocked(self, reason):
        result = self.with_meter()
        self.assertIn(reason, ' '.join(result['pendencias']))
        for key in ('rx_erro_max_db', 'tx_erro_max_db', 'instrumento'):
            self.assertNotIn(key, result)

    def test_instrument_template_and_each_omission(self):
        empty = json.loads((HERE/'instrumento.json').read_bytes())
        self.assertEqual(empty, optical.blank_instrument())
        full, self.spec = self.spec, empty
        self.assertEqual(len(self.with_meter()['pendencias']), 29)
        self.spec = full
        for group in (self.spec, self.spec['rx'], self.spec['tx']):
            for key in group.keys() - {'formato', 'rx', 'tx'}:
                original, group[key] = group[key], None
                with self.subTest(key=key):
                    self.blocked('falta ' + key)
                group[key] = original

    def test_instrument_margins_and_privacy(self):
        self.assertNotIn('instrumento', self.compare())
        self.spec.update(certificado='privado', diagrama='privado', interrupcao='privado')
        result = self.with_meter()
        self.assertFalse(result['pendencias'] or result['ensaio_fisico'])
        self.assertNotIn('privado', str(result))
        self.assertEqual(result['instrumento']['rx'], dict(margem_faixa_db='0.4', menor_janela_ns=9980,
                         janela_min_ns=9500, margem_janela_ns=480))
        self.assertEqual(result['instrumento']['tx'], dict(margem_faixa_db='0.1', menor_janela_ns=9980,
                         janela_min_ns=9900, margem_janela_ns=80))
        self.assertEqual(result['rx_erro_max_db'], '0.4')

    def test_instrument_identity_cannot_be_mixed(self):
        for key in ('origem', 'rodada', 'crc32', *optical.ONU_LABELS, *optical.METER_LABELS):
            previous = self.spec[key]
            self.spec[key] = {'origem': 'bancada', 'crc32': 'deadbeef'}.get(key, 'outra')
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, 'identificação divergente'):
                self.with_meter()
            self.spec[key] = previous

    def test_instrument_dates_and_calendar(self):
        for day in ('2000-01-01', '2000-02-29', '2000-12-31'):
            self.spec['data_medicao'] = day
            self.assertFalse(self.with_meter()['pendencias'])
        for day in ('1999-12-31', '2001-01-01'):
            self.spec['data_medicao'] = day
            self.blocked('validade')
        for day in ('2001-02-29', '20000601', '2000-W05-2', 1):
            self.spec['data_medicao'] = day
            with self.assertRaises(ValueError):
                self.with_meter()

    def test_instrument_flags_and_attenuation(self):
        for flag in ('isolada', 'medidor_rajadas'):
            for doc in (self.spec, self.meter):
                doc[flag] = False
                self.blocked('sem confirmação de ' + flag)
                doc[flag] = True
        self.spec['atenuacao_db'] = '20.000'
        self.assertFalse(self.with_meter()['pendencias'])
        self.spec['atenuacao_db'] = '20.001'
        self.blocked('atenuação diferente')

    def test_instrument_range_includes_uncertainty(self):
        self.spec['rx'].update(min_dbm='-19.6', max_dbm='-19.2')
        self.spec['tx'].update(min_dbm='2.6', max_dbm='2.8')
        self.assertFalse(self.with_meter()['pendencias'])
        for direction, key, altered in (('rx', 'min_dbm', '-19.599'), ('rx', 'max_dbm', '-19.201'),
                                        ('tx', 'min_dbm', '2.601'), ('tx', 'max_dbm', '2.799')):
            mode = self.spec[direction]
            previous, mode[key] = mode[key], altered
            self.blocked('fora da faixa documentada')
            mode[key] = previous

    def test_instrument_minimum_uncertainties(self):
        self.spec['incerteza_min_ns'] = 11
        self.blocked('incerteza de tempo')
        self.spec['incerteza_min_ns'] = 10
        self.meter['leituras'][3]['tx']['incerteza_db'] = '0.099'
        self.blocked('TX · par 4 · incerteza em dB')
        self.meter['leituras'][3]['tx']['incerteza_db'] = None
        self.blocked('Falta referência')

    def test_instrument_shortest_guaranteed_interval(self):
        self.spec['rx']['janela_min_ns'] = 9980
        self.assertFalse(self.with_meter()['pendencias'])
        self.meter['leituras'][2]['rx']['fim_ns'] -= 1
        self.blocked('RX · par 3 · janela garantida')
        self.meter['leituras'][2]['rx']['fim_ns'] = None
        self.blocked('Janela ou instante')

    def test_invalid_instrument_metadata(self):
        for key, value in [('formato', 'v2'), ('crc32', 0), ('medidor_rajadas', 1),
                           ('incerteza_min_ns', False), ('modelo', 'identificador inválido'),
                           ('atenuacao_db', '-1.1'), ('tx', {}), ('rx', dict(self.spec['rx'], min_dbm='0')),
                           ('tx', dict(self.spec['tx'], janela_min_ns=0)), ('extra', 'privado')]:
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
                            janela_min_ns=9980-dt)
                result = self.with_meter()
                self.assertEqual(bool(result['pendencias']), min(a, b, dt) < 0)
                if result['pendencias']:
                    self.assertFalse({'instrumento', 'rx_erro_max_db', 'tx_erro_max_db'} & result.keys())
                else:
                    accepted += 1
                    row = result['instrumento'][direction]
                    self.assertEqual(row['margem_faixa_db'], decimal(min(a, b)))
                    self.assertEqual(row['margem_janela_ns'], dt)
            self.assertEqual(accepted, 729)
            mode.update(values)

    def test_instrument_before_samples(self):
        command = [sys.executable, '-B', optical.__file__]
        for name, missing in [('exemplo-instrumento.json', 0), ('instrumento.json', 29)]:
            proc = subprocess.run([*command, '--instrumento', HERE/name], capture_output=True)
            self.assertEqual(proc.returncode, int(bool(missing)), proc.stderr)
            result = json.loads(proc.stdout)
            self.assertEqual(len(result['pendencias']), missing)
            self.assertEqual(result['etapa'], 'ficha')
            self.assertFalse(result['ensaio_fisico'] or result['sinal_conferido'])
            self.assertNotIn('instrumento', result)
        for options in ([], [ONU], ['--instrumento', HERE/'exemplo-instrumento.json', '--sinal', SIGNAL]):
            proc = subprocess.run([*command, *options], capture_output=True)
            self.assertEqual(proc.returncode, 2)
            self.assertFalse(proc.stdout)

    def test_instrument_cli(self):
        for name, expected in [('exemplo-instrumento.json', 0), ('instrumento.json', 1), ('exemplo-olt.json', 2)]:
            proc = subprocess.run([sys.executable, '-B', optical.__file__, ONU, METER,
                                   '--sinal', SIGNAL, '--instrumento', HERE/name], capture_output=True)
            self.assertEqual(proc.returncode, expected, proc.stderr)
            if expected == 2:
                self.assertFalse(proc.stdout)
            else:
                self.assertEqual('instrumento' in json.loads(proc.stdout), not expected)

    def test_cli(self):
        with tempfile.TemporaryDirectory() as folder:
            local = Path(folder) / 'onu.json'
            def run(raw, expected):
                local.write_bytes(raw)
                proc = subprocess.run([sys.executable, '-B', optical.__file__, local, METER,
                                       '--sinal', SIGNAL], capture_output=True)
                self.assertEqual(proc.returncode, expected, proc.stderr)
                self.assertNotIn(b'privado', proc.stdout + proc.stderr)
                if expected == 2:
                    self.assertFalse(proc.stdout)
                else:
                    self.assertEqual(bool(json.loads(proc.stdout)['pendencias']), bool(expected))
            run(ONU.read_bytes(), 0)
            self.onu['leituras'][0]['tx']['ns'] = None
            run(json.dumps(self.onu).encode(), 1)
            run(b'{"privado":0,"privado":1}', 2)
            run(b'{"privado":0,' + ONU.read_bytes()[1:], 2)
            run(b'x' * 65537, 2)


class ReceiveCalibration(unittest.TestCase):
    def setUp(self):
        self.data = json.loads((HERE/'exemplo-ajuste-rx.json').read_bytes())
        self.rows = self.data['leituras']

    def test_calibration_and_holdout(self):
        result = rx.check(self.data, CRC)
        self.assertFalse(result['aplicado'] or result['ensaio_fisico'] or result['pendencias'])
        self.assertEqual(result['somar_rx_db'], '0.5')
        self.assertEqual(result['faixa_bruta_dbm'], ['-24.4', '-14.6'])
        self.assertEqual(result['validacao'], dict(pontos=2, erro_bruto_db='0.6', erro_corrigido_db='0.2'))
        self.rows[-1]['onu_dbm'] = '-16.35'
        self.assertEqual(rx.check(self.data, CRC)['somar_rx_db'], '0.5')
        self.rows[-1]['onu_dbm'] = '-16.349'
        result = rx.check(self.data, CRC)
        self.assertNotIn('somar_rx_db', result)
        self.assertEqual(result['validacao']['erro_corrigido_db'], '0.251')
        self.assertTrue(result['pendencias'])

    def test_asymmetric_errors_and_negative_offset(self):
        self.rows[0]['incerteza_db'] = '0.101'
        report = rx.check(self.data, CRC)
        self.assertEqual(report['somar_rx_db'], '0.4995')
        self.assertEqual(report['ajuste']['erro_corrigido_db'], '0.2005')
        for row in self.rows:
            row['onu_dbm'], row['referencia_dbm'] = row['referencia_dbm'], row['onu_dbm']
        self.assertEqual(rx.check(self.data, CRC)['somar_rx_db'], '-0.4995')

    def test_reject_worse_validation_even_inside_tolerance(self):
        self.data['tolerancia_db'] = '0.7'
        for row in self.rows[-2:]:
            row['onu_dbm'] = row['referencia_dbm']
        report = rx.check(self.data, CRC)
        self.assertNotIn('somar_rx_db', report)
        self.assertIn('aumentou', ' '.join(report['pendencias']))

    def test_missing_observations(self):
        for section in (self.data, self.data['rx'], *self.rows):
            for key, original in section.items():
                with self.subTest(key=key), self.assertRaises(ValueError):
                    section[key] = None
                    rx.check(self.data, CRC)
                section[key] = original

    def test_reject_unqualified_samples(self):
        for obj, key, bad in (
                (self.data, 'origem', 'outra'), (self.data, 'isolada', False),
                (self.data, 'data_medicao', '2001-01-01'), (self.data, 'crc32', '00000000'),
                (self.rows[0], 'alimentado', False), (self.rows[0], 'tx_inibido', 1),
                (self.rows[0], 'tx_inibido', False), (self.rows[0], 'los', True),
                (self.rows[0], 'incerteza_db', '0.099'), (self.rows[1], 'ns', 21019),
                (self.rows[1], 'inicio_ns', 11020), (self.rows[0], 'fim_ns', 10519),
                (self.rows[1], 'referencia_dbm', '-25.0'), (self.rows[-1], 'onu_dbm', '-14.599'),
                (self.rows[-1], 'fase', 'ajuste'), (self.rows[-1], 'onu_dbm', '-22.5'),
                (self.rows[0], 'referencia_dbm', '-27.0'), (self.rows[0], 'onu_dbm', '-28.1'),
                (self.rows[0], 'onu_dbm', '-8.0'), (self.rows[1], 'onu_dbm', 0)):
            with self.subTest(key=key, bad=bad), self.assertRaises(ValueError):
                original, obj[key] = obj[key], bad
                rx.check(self.data, CRC)
            obj[key] = original
        self.data['rx']['max_dbm'] = '0'
        self.rows[2]['referencia_dbm'] = '-8.1'
        with self.assertRaises(ValueError):
            rx.check(self.data, CRC)

    def test_cli(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)/'observacoes.json'
            self.data['placa'] = 'privado'
            for status in (0, 1, 2):
                if status == 1:
                    self.data['tolerancia_db'] = '0.19'
                raw = json.dumps(self.data)
                if status == 2:
                    raw = '{"placa":"privado",' + raw[1:]
                path.write_text(raw)
                run = subprocess.run([sys.executable, '-B', rx.__file__, path], capture_output=True)
                self.assertEqual(run.returncode, status, run.stderr)
                self.assertNotIn(b'privado', run.stdout + run.stderr)
                self.assertEqual(b'somar_rx_db' in run.stdout, status == 0)


if __name__ == '__main__':
    unittest.main()
