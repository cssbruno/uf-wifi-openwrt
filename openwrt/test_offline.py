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

import capture
import verify
import image as firmware
import offline


class ProtectionTests(unittest.TestCase):
    def setUp(self):
        self.raw = (firmware.HERE/'gpon/exemplo-protecao.json').read_bytes()
        self.case = json.loads(self.raw)
        self.crc = self.case['crc32']
        self.trials = self.case['ensaios']

    def check(self, **change):
        return offline.check_protection(dict(self.case, **change), self.crc, offline._guard)

    def test_seven_traces(self):
        result, issues = self.check()
        self.assertEqual(issues, [])
        self.assertEqual(result['origem'], 'simulacao')
        trials = result['ensaios']
        self.assertEqual(result['formato'], 'v3')
        self.assertEqual([t['eventos'] for t in trials.values()], [9, 11, 9, 9, 10, 12, 13])
        self.assertEqual(trials['reset']['intervalos_us'],
                         {'partida_max': 179, 'estabilizacao_min': 71, 'desligamento_max': 35})
        for name in ('erro_i2c', 'perda_alimentacao'):
            self.assertEqual(trials[name]['intervalos_us']['desligamento_max'], 54)
            self.assertEqual(trials[name]['parada_controlador_max_us'], 35)
        self.assertTrue(self.check(crc32='ffffffff')[1])
        for flag in ('mesma_inicializacao', 'retorno_independente', 'inibicao_continua'):
            for status in (False, None):
                self.trials['partida'][flag] = status
                self.assertTrue(self.check()[1])
                self.trials['partida'][flag] = True

    def test_gpio_return_windows(self):
        result, issues = self.check()
        self.assertFalse(result['gpio_informado'])
        self.assertFalse(issues)
        for name, trial in result['ensaios'].items():
            self.assertEqual(trial['retorno_energia_us'],
                             dict(presente_max=29, ausente_max=14 if name.startswith('dma_') else 19,
                                  ausente_antes_do_corte=name == 'perda_alimentacao'))
        passed = 0
        for rise, fall, poll in product([28, 29, 30, 31], [14, 18, 19, 20, 21], [1, 14, 20, 21, 30]):
            result, issues = self.check(gpio=dict(rise_us=rise, fall_us=fall, poll_us=poll))
            self.assertTrue(result['gpio_informado'])
            self.assertEqual(not issues, rise > 29 and fall > 19 and poll <= min(rise, fall))
            passed += not issues
        self.assertEqual(passed, 14)
        for e in self.trials['perda_alimentacao']['eventos']:
            if e['evento'] == 'desligar':
                e['alimentado'] = None
        result, issues = self.check()
        self.assertTrue(issues)
        self.assertIsNone(result['ensaios']['perda_alimentacao']['retorno_energia_us']['ausente_antes_do_corte'])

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
        del self.case['controlador']
        with self.assertRaises(ValueError):
            self.check(protecao='v2', gpio=config)

    def test_v1_and_v2_are_distinct(self):
        with self.assertRaises(ValueError):
            self.check(protecao='v2')
        del self.case['controlador']
        self.case['protecao'] = 'v2'
        with self.assertRaises(ValueError):
            self.check()
        for trial in self.trials.values():
            trial['eventos'] = [e for e in trial['eventos']
                                if e['evento'] not in ('inicio_parada', 'corte_observado')]
        summary, issues = self.check()
        self.assertFalse(issues)
        self.assertEqual(summary['formato'], 'v2')
        self.assertEqual(sum(t['eventos'] for t in summary['ensaios'].values()), 59)
        self.assertNotIn('parada_controlador_max_us', summary['ensaios']['reset'])
        self.assertEqual(summary['ensaios']['reset']['intervalos_us']['desligamento_max'], 29)
        original = {k: v for k, v in self.trials.items() if not k.startswith('dma_')}
        result, issues = self.check(protecao='v1', ensaios=original)
        self.assertEqual(issues, [])
        self.assertEqual(set(result['ensaios']), {'partida', 'reset', 'erro_i2c', 'perda_alimentacao'})
        with self.assertRaises(ValueError):
            self.check(protecao='v1')
        for key in self.trials.keys() - original.keys():
            with self.assertRaises(ValueError):
                self.check(ensaios={k: v for k, v in self.trials.items() if k != key})

    def test_startup_dma_cutoff(self):
        result, issues = self.check()
        self.assertFalse(issues)
        names = ['dma_antes_reset', 'dma_apos_reset', 'dma_antes_o2']
        for name, start in zip(names, (154, 189, 202)):
            self.assertEqual(result['ensaios'][name]['intervalos_us'],
                             dict(partida_max=start, estabilizacao_min=71, desligamento_max=36))
            trial = self.trials[name]
            for guard in ['guard=idle last=irq phase=0 trips=1', 'guard=idle last=dma phase=2 trips=1',
                          'guard=idle last=dma phase=0 trips=2', 'guard=blocked last=dma phase=0 trips=1']:
                changed = dict(self.trials, **{name: dict(trial, guard_depois=guard)})
                self.assertTrue(self.check(ensaios=changed)[1])
            for other in names:
                if other != name:
                    with self.assertRaises(ValueError):
                        self.check(ensaios=dict(self.trials, **{name: self.trials[other]}))
            # The delay before the command counts towards the shutdown
            # limit. A fast acknowledgement alone cannot pass this check.
            events = trial['eventos']
            t = events[-5]['us']
            for e, delay in zip(events[-4:], (50, 60, 66, 72)):
                e['us'] = t + delay
            self.assertTrue(any(name + ' · ' in err and 'desligamento_max' in err
                                for err in self.check()[1]))
            self.assertNotIn('shutdown_timeout_us', ' '.join(self.check()[1]))
            for e, delay in zip(events[-4:], (6, 12, 22, 32)):
                e['us'] = t + delay

    def test_every_checkpoint(self):
        for name, trial in self.trials.items():
            for row in trial['eventos']:
                for key in ('tx_inibido', 'alimentado', 'us'):
                    original = row[key]
                    for bad in (None, 10000 if key == 'us' else not original):
                        row[key] = bad
                        self.assertTrue(self.check()[1], (name, row['evento'], key, bad))
                    row[key] = original
        self.assertEqual(self.check()[1], [])

    def test_uncertain_timing(self):
        limits = {'estabilizacao_min': 65, 'partida_max': 1000, 'desligamento_max': 54}
        self.assertEqual(self.check(limites_us=limits)[1], [])
        for key, beyond in zip(limits, (66, 999, 53)):
            for bad in (beyond, None):
                self.assertTrue(self.check(limites_us=dict(limits, **{key: bad}))[1])
        for uncertainty in (None, 10):
            summary, issues = self.check(incerteza_us=uncertainty)
            self.assertTrue(issues)
            self.assertNotIn('intervalos_us', summary['ensaios']['reset'])
        for invalid in (True, -1, 1.1, '0', 1 << 63):
            with self.assertRaises(ValueError):
                self.check(incerteza_us=invalid)

    def test_driver_timing_contract(self):
        cfg = self.case['controlador']
        for key in cfg:
            for bad in (True, -1, 0, '1', 1.5, 1 << 32):
                with self.assertRaises(ValueError):
                    self.check(controlador=dict(cfg, **{key: bad}))
            self.assertIn(key, ' '.join(self.check(controlador=dict(cfg, **{key: None}))[1]))
            with self.assertRaises(ValueError):
                self.check(controlador={k: v for k, v in cfg.items() if k != key})
        for invalid in (None, {}, dict(cfg, extra=1)):
            with self.assertRaises(ValueError):
                self.check(controlador=invalid)
        for key, bad in (('settle_us', 59), ('startup_timeout_ms', 2), ('shutdown_timeout_us', 71)):
            self.assertIn('limite documentado · ' + key, ' '.join(self.check(controlador=dict(cfg, **{key: bad}))[1]))
        self.assertIn('sem espaço', ' '.join(self.check(controlador=dict(cfg, settle_us=1000))[1]))
        with self.assertRaises(ValueError):
            self.check(limites_us=dict(self.case['limites_us'], estabilizacao_min=0))

    def test_driver_time_boundaries(self):
        cfg = dict(self.case['controlador'], settle_us=71, shutdown_timeout_us=35)
        self.assertFalse(self.check(controlador=cfg)[1])
        for field, bad in (('settle_us', 72), ('shutdown_timeout_us', 34)):
            self.assertIn(field, ' '.join(self.check(controlador=dict(cfg, **{field: bad}))[1]))
        # The controller must still be inside the startup window at the
        # last checkpoint. Include uncertainty on both ends.
        for e in self.trials['partida']['eventos'][4:]:
            e['us'] += 870
        self.assertFalse(self.check()[1])
        for e in self.trials['partida']['eventos'][4:]:
            e['us'] += 1
        self.assertEqual(self.check()[1], ['partida · Partida atingiu startup_timeout_ms'])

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
            self.assertEqual(not self.check(controlador=cfg)[1], expected, cfg)

    def test_two_distinct_off_observations(self):
        for trial in self.trials.values():
            first, last = trial['eventos'][-2:]
            for key in ('us', 'evento'):
                original = last[key]
                last[key] = first[key]
                if key == 'us':
                    self.assertIn('Ordem temporal', ' '.join(self.check()[1]))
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
            self.trials['erro_i2c']['guard_depois'] = invalid
            self.assertTrue(self.check()[1])
        row = self.trials['erro_i2c']
        row['guard_antes'] = row['guard_depois'] = 'guard=idle last=profile phase=0 trips=4294967295'
        self.assertIn('saturado', ' '.join(self.check()[1]))
        row['guard_antes'] = 'guard=idle last=profile phase=0 trips=4294967294'
        self.assertIn('saturado', ' '.join(self.check()[1]))
        row['guard_antes'] = 'guard=blocked last=shutdown phase=0 trips=4294967294'
        self.assertTrue(self.check()[1])

    def test_strict_protection(self):
        for change in ({'extra': 1}, {'origem': 'rede'}, {'ensaios': {}},
                       {'limites_us': {}}, {'protecao': 'v4'}):
            with self.assertRaises(ValueError):
                self.check(**change)
        for key, value in (('us', True), ('alimentado', 0), ('tx_inibido', 'sim'),
                           ('evento', 'desligar'), ('extra', [])):
            case = json.loads(self.raw)
            case['ensaios']['reset']['eventos'][0][key] = value
            with self.assertRaises(ValueError):
                self.check(**case)
        self.trials['partida']['eventos'].pop()
        with self.assertRaises(ValueError):
            self.check()

    def test_protection_cli(self):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root)/'trace.json'
            cmd = ['python3', '-B', firmware.HERE/'offline.py', '--protecao', path, '--json']
            for raw, extra, expected in (
                (self.raw, [], 0), (self.raw.replace(self.crc.encode(), b'ffffffff'), [], 1),
                (self.raw.replace(b'"protecao":', b'"privado":"DADO_OCULTO","protecao":'), [], 2),
                (self.raw.replace(b'"us": 0', b'"us": 0, "us": 1'), [], 2),
                (self.raw, ['--medicoes', path], 2),
            ):
                path.write_bytes(raw)
                result = subprocess.run([*cmd, *extra], capture_output=True)
                self.assertEqual(result.returncode, expected)
                self.assertNotIn(b'DADO_OCULTO', result.stdout + result.stderr)
                if expected != 2:
                    record = json.loads(result.stdout)
                    self.assertFalse(record['ensaio_fisico'])
                    self.assertEqual(record['protecao']['origem'], 'simulacao')
                    self.assertEqual(bool(record['divergencias']), bool(expected))


class ServiceTests(unittest.TestCase):
    def lan_example(self):
        return json.loads((firmware.HERE/'gpon/exemplo-lan.json').read_bytes())

    def test_lan_directions_and_thresholds(self):
        doc = self.lan_example()
        crc = doc['crc32']
        doc['portas'].reverse()
        summary, issues = offline.check_lan(doc, crc)
        self.assertEqual(issues, [])
        self.assertEqual([p['conector'] for p in summary['portas']], [1, 2, 3, 4])
        self.assertEqual(summary['portas'][0]['antes']['pc_para_onu']['mbps'], 80)
        for port in doc['portas']:
            for when in ('antes', 'depois'):
                for key in ('pc_para_onu', 'onu_para_pc'):
                    sample = port[when][key]
                    original = sample.copy()
                    # One loss in 10,000 and exactly 50 Mbit/s both pass.
                    sample.update(recebidos=9999, duracao_us=1599840)
                    self.assertEqual(offline.check_lan(doc, crc)[1], [])
                    for changes, message in ((dict(recebidos=9998), 'Perda'), (dict(duracao_us=1599841), 'Vazão'),
                                             (dict(duracao_us=79999), 'capacidade')):
                        port[when][key] = dict(sample, **changes)
                        errors = offline.check_lan(doc, crc)[1]
                        self.assertTrue(any(key in e and when in e and message in e for e in errors))
                    port[when][key] = original

    def test_lan_mapping_and_recovery(self):
        doc = self.lan_example()
        crc = doc['crc32']
        self.assertTrue(offline.check_lan(doc, 'ffffffff')[1])
        a, b = doc['portas'][:2]
        for target, changes in [(a, {'conector': b['conector'], 'porta': b['porta'], 'phy': b['phy'],
                                     'queda_confirmada': None, 'retorno_ms': 5001, 'quadros_fora_da_porta': 1}),
                                (a['depois'], {'velocidade_mbps': 100, 'duplex': 'half', 'gmac': None,
                                               'erros': 1, 'descartes': 1}),
                                (doc['limites'], dict.fromkeys(doc['limites']))]:
            for key, bad in changes.items():
                original = target[key]
                target[key] = bad
                self.assertTrue(offline.check_lan(doc, crc)[1], key)
                target[key] = original
        a['retorno_ms'] = 5000
        self.assertFalse(offline.check_lan(doc, crc)[1])

    def test_lan_strict_fields(self):
        doc = self.lan_example()
        port = doc['portas'][0]
        sample = port['antes']['pc_para_onu']
        for target, changes in [(doc, {'portas': doc['portas'][:3], 'carga_bytes': True, 'origem': 'internet'}),
                                (port, {'porta': 'wan', 'phy': -1, 'queda_confirmada': 1, 'retorno_ms': 0}),
                                (sample, {'enviados': 0, 'recebidos': 10001, 'duracao_us': 1.5}),
                                (doc['limites'], {'perda_max_ppm': 1000001})]:
            for key, bad in changes.items():
                original = target[key]
                target[key] = bad
                with self.subTest(key=key), self.assertRaises(ValueError):
                    offline.check_lan(doc, doc['crc32'])
                target[key] = original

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
            cmd = ['python3', '-B', firmware.HERE/'offline.py', '--json', '--matriz-lan', matrix]
            for extra, status in (([], 0), (['--portas', *ports], 0), (['--portas', *ports[1:]], 1),
                                  (['--retorno', matrix], 2)):
                matrix.write_text(json.dumps(doc))
                run = subprocess.run(cmd + extra, capture_output=True)
                self.assertEqual(run.returncode, status, run.stderr)
                if status != 2:
                    parsed = json.loads(run.stdout)
                    self.assertFalse(parsed['ensaio_fisico'])
                    self.assertEqual(parsed['matriz_lan']['portas_conferidas'], bool(extra) and not status)
            for when in ('antes', 'depois'):
                doc['portas'][0][when]['duplex'] = 'half'
            matrix.write_text(json.dumps(doc))
            run = subprocess.run(cmd + ['--portas', *ports], capture_output=True)
            self.assertEqual(run.returncode, 1)
            self.assertIn('Negociação', ' '.join(json.loads(run.stdout)['divergencias']))
            matrix.write_text(json.dumps(dict(doc, extra='NAO_PUBLICAR')))
            run = subprocess.run(cmd, capture_output=True)
            self.assertEqual(run.returncode, 2)
            self.assertNotIn(b'NAO_PUBLICAR', run.stdout + run.stderr)

    def traffic_example(self):
        path = firmware.HERE/'gpon/exemplo-trafego.json'
        doc = json.loads(path.read_bytes())
        return doc, doc['crc32']

    def test_duplex_measurements(self):
        doc, crc = self.traffic_example()
        summary, errors = offline.compare_traffic(json.dumps(doc), crc)
        self.assertEqual(errors, [])
        self.assertEqual(summary['origem'], 'qemu')
        self.assertFalse(summary['serie_conferida'])
        self.assertEqual(len(summary['rodadas']), 11)
        self.assertEqual(summary['consultas_dns'], 14)
        self.assertEqual(summary['ecos_udp'], 352)
        for row in summary['rodadas']:
            self.assertEqual(row['mtu_ipv4'], 1500)
            self.assertEqual(row['udp_duplex']['bytes_por_sentido'], 26624)
            self.assertEqual(row['tcp_duplex']['bytes_por_sentido'], 131072)
            self.assertGreaterEqual(min(row['descritores_tx'], row['quadros_rx']), 179)
        for protocol in ('tcp', 'udp'):
            tests = [r[protocol+'_duplex'] for r in summary['rodadas']]
            expected = sum(r['bytes_por_sentido'] for r in tests)*8000 / sum(r['duracao_ns'] for r in tests)
            self.assertEqual(summary[protocol+'_duplex_mbps_por_sentido'], round(expected, 3))
        self.assertEqual([(r['de'], r['para']) for r in summary['falhas']], [(6, 7), (8, 9), (9, 10), (10, 11)])
        self.assertTrue(all(0 < f['fechamento_ns'] < f['retomada_ns'] for f in summary['falhas']))

    def test_traffic_strict_format(self):
        doc, crc = self.traffic_example()
        rows = doc['leituras']
        for invalid in (dict(doc, origem='bancada'), dict(doc, serie_sha256=None), dict(doc, extra=True),
                        dict(doc, leituras=rows[1:]), dict(doc, leituras=rows+[rows[-1]]),
                        dict(doc, leituras=rows[:4]+[[]]), dict(doc, leituras=[*rows[:3], *rows[4:]])):
            with self.assertRaises(ValueError):
                offline.compare_traffic(json.dumps(invalid), crc)
        raw = json.dumps(doc)
        for old, new in (('bytes_each=131072', 'bytes_each=131071'), ('udp=32/32', 'udp=31/32'),
                         ('mtu=1500', 'mtu=1492'), ('rejected=1501', 'rejected=1499'),
                         ('management=unreachable', 'management=ok'), ('source=ok', 'source=bad'),
                         ('Path outage supply', 'Path outage los'), ('blocks=32', 'blocks=031'),
                         ('Path ready pon0 ', 'Path ready pon0.600 '), ('"formato":', '"formato": "v1","formato":')):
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
                self.assertFalse(summary['serie_conferida'])

    def test_traffic_binding_and_queues(self):
        self.check_traffic_changes([
            (r'Path after binding=v1 epoch=\d+', 'Path after binding=v1 epoch=1', 'Concessão mudou'),
            (r'Path after ingress=v1 accepted=\d+', 'Path after ingress=v1 accepted=10', 'insuficientes'),
            (r'Path after data=v1 posted=\d+', 'Path after data=v1 posted=1', 'saldo incorreto'),
            (r'pending=0', 'pending=1', 'saldo incorreto'),
            (r'busy=0', 'busy=1', 'saldo incorreto'),
            (r'accepted=\d+ stale=0', 'accepted=4294967295 stale=0', 'saldo incorreto'),
            (r'Guest WAN wan=v2 vid=600 ifindex=\d+', 'Guest WAN wan=v2 vid=600 ifindex=7', 'WAN'),
            (r'Guest DHCP 600 round=1 generation=\d+', 'Guest DHCP 600 round=1 generation=1', 'WAN'),
            (r'stale=1"', 'stale=0"', 'WAN'),
            (r'Lease renewed wan=v2 vid=600 ifindex=\d+', 'Lease renewed wan=v2 vid=600 ifindex=99', 'WAN')])

    def test_traffic_clock_and_dns(self):
        self.check_traffic_changes([
            (r'p95_ns=\d+', 'p95_ns=1', 'Tempos de tráfego'),
            (r'bytes_each=131072 ns=\d+', 'bytes_each=131072 ns=99999999999999', 'Tempos de tráfego'),
            (r'closed_ns=\d+', 'closed_ns=1', 'janela de tráfego'),
            (r'start_ns=\d+', 'start_ns=1', 'janela de tráfego'),
            (r'ifindex=\d+ management=', 'ifindex=999 management=', 'Resposta DNS'),
            (r'Path DNS pon0.600 stamp_ns=\d+', 'Path DNS pon0.600 stamp_ns=99999999999999', 'consulta repetida'),
            (r'Path ready pon0.303 dhcp=0 ifindex=\d+', 'Path ready pon0.303 dhcp=0 ifindex=6', 'reutilizado')])

    def test_traffic_filters_and_recovery_boundaries(self):
        import traffic_report
        doc, crc = self.traffic_example()
        log = '\r\n'.join(['unrelated text', *doc['leituras'], 'other console text']).encode()
        self.assertEqual(traffic_report.export(log, crc, b'zip')['leituras'], doc['leituras'])
        rows = traffic_report.decode(doc)
        for index in (5, 7, 8, 9):
            current, following = rows[index:index+2]
            trial = dict(antes=dict(current['before'], wan=current['active']),
                         durante=dict(current['after'], wan=current['last']),
                         depois=dict(following['before'], wan=following['initial'],
                                     wan_ativa=following['active']))
            self.assertTrue(offline._match_outage(current, following, trial))
            for phase, field in (('antes', 'wan'), ('durante', 'wan'), ('depois', 'wan_ativa'), ('depois', 'onu')):
                altered = {**trial, phase: {**trial[phase], field: 'other'}}
                self.assertFalse(offline._match_outage(current, following, altered))
            trial['durante']['data'] = current['before']['data']
            self.assertFalse(offline._match_outage(current, following, trial))

    def test_traffic_cli(self):
        doc, crc = self.traffic_example()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'traffic.json'
            command = ['python3', '-B', firmware.HERE/'offline.py', '--trafego', path, '--json']
            for data, extra, code in ((doc, [], 0), (dict(doc, crc32='ffffffff'), [], 1),
                                      (dict(doc, unexpected='PRIVATE_EXAMPLE'), [], 2),
                                      (doc, ['--comparar', path], 2), (doc, ['--wan', path], 2)):
                path.write_text(json.dumps(data))
                run = subprocess.run([*command, *extra], capture_output=True)
                self.assertEqual(run.returncode, code, run.stderr)
                self.assertNotIn(b'PRIVATE_EXAMPLE', run.stdout + run.stderr)
                if code != 2:
                    result = json.loads(run.stdout)
                    self.assertFalse(result['ensaio_fisico'])
                    self.assertEqual(result['crc32'], crc)
                    self.assertEqual(bool(result['divergencias']), bool(code))

    @staticmethod
    def descriptor_example():
        return json.loads((firmware.HERE/'gpon/exemplo-descritores.json').read_bytes())

    def test_descriptor_fields(self):
        doc = self.descriptor_example()
        check = lambda sample: offline.check_descriptors(sample, doc['crc32'])[1]
        self.assertEqual(check(doc), [])
        basic = dict(doc, estendido=False, amostras=doc['amostras'][:2])
        self.assertEqual(check(basic), [])
        self.assertTrue(check(dict(basic, estendido=True)))
        self.assertTrue(check(dict(doc, estendido=False)))
        self.assertTrue(check(dict(doc, amostras=[])))
        self.assertTrue(check(dict(doc, crc32=None)))
        for name, val in (('posicoes', 4), ('posicoes', 2049), ('passo', 1980),
                          ('passo', 2047), ('passo', 4096), ('deslocamento', 70)):
            rx = dict(doc['rx'], **{name: val})
            rx['leituras'] = [dict(row, **{name: val}) for row in rx['leituras']]
            self.assertTrue(check(dict(doc, rx=rx)))
        for tx in (dict(posicoes=8), dict(posicoes=24), dict(fila_api=0), dict(poll=0)):
            self.assertTrue(check(dict(doc, tx={**doc['tx'], **tx})))
        reads = doc['rx']['leituras']
        for rows in (reads[:1], reads * 2):
            self.assertTrue(check(dict(doc, rx=dict(doc['rx'], leituras=rows))))
        for i, row in enumerate(reads):
            for field in row:
                for value in (None, False if field == 'base_confere' else row[field] + 1):
                    altered = reads.copy()
                    altered[i] = dict(row, **{field: value})
                    self.assertTrue(check(dict(doc, rx=dict(doc['rx'], leituras=altered))))
        for i, row in enumerate(doc['amostras']):
            for changes in (dict(dma_confere=None), dict(fcs_no_buffer=True),
                            dict(integridade_omci=False), dict(indice=2048), dict(bytes_omci=13),
                            dict(bytes_omci=1981), dict(devolvido=[None, *row['devolvido'][1:]])):
                samples = doc['amostras'].copy()
                samples[i] = dict(row, **changes)
                self.assertTrue(check(dict(doc, amostras=samples)))
        for changes in (dict(endereco=0), dict(publicado=['00000000']),
                        dict(devolvido=['8000000X'] * 3), dict(bytes_omci=True),
                        dict(indice=-1), dict(fcs_no_buffer=0)):
            with self.assertRaises(ValueError):
                check(dict(doc, amostras=[dict(doc['amostras'][0], **changes)]))

    def test_descriptor_session(self):
        doc = self.descriptor_example()
        gpon = firmware.HERE/'gpon'
        binding = offline.parse_binding((gpon/'exemplo-onu.txt').read_bytes())
        for queues in (self.legacy_queue_sample(), json.loads((gpon/'exemplo-filas.json').read_bytes())):
            def check(sample, pair=binding, trace=queues):
                return offline.check_descriptors(sample, doc['crc32'], pair, trace)[1]
            self.assertEqual(check(doc), [])
            for changes in (dict(epoch=3), dict(omcc_gem=426), dict(origem='bancada')):
                self.assertTrue(check(dict(doc, **changes)))
            self.assertTrue(check(doc, trace=dict(queues, sid_omcc=65)))
            extended = (binding[0], dict(binding[1], omci='estendido'))
            self.assertTrue(check(dict(doc, estendido=False, amostras=doc['amostras'][:2]), extended))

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
                valid = !!(a & BIT(30)) == last &&
                    uf_gmac_rx_done(&frame, &desc, 0, 2046) == (int)len &&
                    !uf_gmac_mgmt_rx_size(&frame, UF_9607C_OMCI_REASON, 64, len, ext);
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
            valid = uf_gmac_pon_tx_returned(&desc, len, last, true, 64);
        }
        printf("%d\n", valid);
    }
    return 0;
}
'''
        doc = self.descriptor_example()
        cases, expected = [], []
        for row in doc['amostras']:
            direction = row['sentido']
            for field in ('publicado', 'devolvido'):
                words = row[field]
                for bit in range(-1, 32 * len(words)):
                    saved = words[bit // 32]
                    if bit >= 0:
                        words[bit // 32] = f'{int(saved, 16) ^ (1 << (bit % 32)):08x}'
                    meta = [int(direction == 'rx'), int(field == 'publicado'), int(row['formato'] == 'estendido'),
                            row['bytes_omci'], row['indice'], doc[direction]['posicoes']]
                    cases.append(' '.join([*map(str, meta), *words, *(['0'] if direction == 'rx' else [])]))
                    expected.append('0' if offline.check_descriptors(doc, doc['crc32'])[1] else '1')
                    words[bit // 32] = saved
        self.assertEqual(len(cases), 896 + 8)
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'controls'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', gpon,
                            '-x', 'c', '-', '-o', exe], input=source, text=True, check=True)
            actual = subprocess.check_output([exe], input='\n'.join(cases), text=True).splitlines()
        self.assertEqual(actual, expected)

    def test_descriptor_cli(self):
        gpon = firmware.HERE/'gpon'
        doc = (gpon/'exemplo-descritores.json').read_bytes()
        pair = ['--olt', gpon/'exemplo-olt.json', '--onu', gpon/'exemplo-onu.txt']
        combined = [*pair, '--filas', gpon/'exemplo-filas.json', '--wan', gpon/'exemplo-wan.txt']
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'controls'
            cmd = ['python3', '-B', firmware.HERE/'offline.py', '--descritores-omci', path, '--json']
            for raw, args, code in ((doc, [], 0), (doc, pair, 0), (doc, combined, 0),
                                    (doc.replace(b'30000030', b'b0000030'), combined, 1),
                                    (doc.replace(b'"epoch": 2', b'"epoch": 3'), combined, 1),
                                    (doc.replace(b'{', b'{"origem":"private-record",', 1), [], 2),
                                    (doc.replace(b'{', b'{"sdu":"private-record",', 1), [], 2),
                                    (doc, ['--trafego', path], 2)):
                path.write_bytes(raw)
                res = subprocess.run([*cmd, *args], capture_output=True)
                self.assertEqual(res.returncode, code, res.stderr)
                self.assertNotIn(b'private-record', res.stdout + res.stderr)
                if code != 2:
                    result = json.loads(res.stdout)
                    self.assertFalse(result['ensaio_fisico'])
                    self.assertEqual(bool(result['divergencias']), bool(code))
                    self.assertEqual(result['descritores_omci']['vinculo_incluido'], bool(args))
                    self.assertEqual(result['descritores_omci']['filas_incluidas'], args == combined)
                    self.assertNotIn(b'9ca00000', res.stdout)

    def test_queue_example_matches_guest(self):
        # Extract the guest's actual declarations. Avoid duplicating the
        # accepted SID pairs or the VLAN list in the Python comparator.
        gpon = firmware.HERE/'gpon'
        example = json.loads((gpon/'exemplo-filas.json').read_bytes())
        tables = (gpon/'vm/tables.h').read_text()
        routes = tables[tables.index('#define GUEST_ROUTE'):tables.index('#undef GUEST_ROUTE')]
        source = '#include <errno.h>\n#include <stdio.h>\n#include "rtl9607c_data.h"\n' + routes + r'''
int main(void)
{
    unsigned int n = sizeof(guest_routes) / sizeof(guest_routes[0]);
    if (!uf_queue_routes_valid(guest_routes, n, 0x8001, 64))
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
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', gpon,
                            '-x', 'c', '-', '-o', exe], input=source, text=True, check=True)
            observed = subprocess.check_output([exe], text=True).splitlines()
        names = ('tcont', 'ctp', 'fila_us', 'fila_ds', 'descritor_us', 'descritor_ds',
                 'sid_rx', 'sid_tx', 'slot', 'trafego', 'sem_tag')
        self.assertEqual([list(map(int, row.split())) for row in observed],
                         [[*(int(route[k]) for k in names), *route['vlans']] for route in example['rotas']])

    @staticmethod
    def legacy_queue_sample():
        sample = json.loads((firmware.HERE/'gpon/exemplo-filas.json').read_bytes())
        live = sample.pop('leituras')[3]
        sample.pop('oferta')
        return dict(sample, formato='v1',
                    leitura={k: v for k, v in live.items() if k not in ('fase', 'ns', 'rx_ocioso', 'tx_ocioso')})

    def test_queue_binding(self):
        gpon = firmware.HERE/'gpon'
        sample = self.legacy_queue_sample()
        session, service = offline.parse_binding((gpon/'exemplo-onu.txt').read_bytes())
        def check(doc, active=service):
            return offline.check_queues(doc, sample['crc32'], session, active)
        self.assertEqual(check(sample), ({'origem': 'simulacao', 'rotas': 3, 'rota': 2}, []))
        for i, route in enumerate(sample['rotas'], 1):
            row = {k: v for k, v in route.items() if k not in ('vlans', 'sem_tag')}
            active = dict(service, vlans=route['vlans'], sem_tag=route['sem_tag'])
            self.assertEqual(check(dict(sample, leitura={**sample['leitura'], **row}), active)[0]['rota'], i)
        for name, value in sample['leitura'].items():
            for replacement in (None, False if type(value) is bool else value + 1):
                with self.subTest(field=name, replacement=replacement):
                    record = dict(sample, leitura={**sample['leitura'], name: replacement})
                    summary, issues = check(record)
                    self.assertTrue(issues)
                    self.assertIsNone(summary['rota'])
        for change in ({'leitura': None}, {'slot_omcc': 17}, {'sid_omcc': 53}, {'sid_omcc': 88},
                       {'crc32': 'ffffffff'}, {'rotas': sample['rotas'] + [dict(sample['rotas'][0], slot=4)]}):
            self.assertTrue(check(dict(sample, **change))[1])
        for change in ({'trafego': 4}, {'vlans': [4084]}, {'vlans': [600, 600]},
                       {'vlans': [600, 202]}, {'vlans': []}, {'tcont': 1}):
            routes = [dict(sample['rotas'][0], **change), *sample['rotas'][1:]]
            self.assertTrue(check(dict(sample, rotas=routes))[1])
        implicit = dict(service, alloc_id=service['onu_id'])
        self.assertFalse(check(dict(sample, slot_omcc=17), implicit)[1])
        self.assertTrue(check(sample, implicit)[1])

    def test_queue_input_rejects_unknown_fields(self):
        sample = self.legacy_queue_sample()
        session, service = offline.parse_binding((firmware.HERE/'gpon/exemplo-onu.txt').read_bytes())
        for change in ({'leitura': dict(sample['leitura'], extra='data')}, {'serial': ''},
                       {'sid_omcc': True}, {'slot_omcc': 32}, {'rotas': []},
                       {'leitura': dict(sample['leitura'], tx_ativo=1)},
                       {'leitura': dict(sample['leitura'], generation=1 << 32)},
                       {'rotas': [dict(sample['rotas'][0], sid_tx=128)]}):
            with self.assertRaises(ValueError):
                offline.check_queues(dict(sample, **change), sample['crc32'], session, service)

    def test_queue_cycle(self):
        gpon = firmware.HERE/'gpon'
        sample = json.loads((gpon/'exemplo-filas.json').read_bytes())
        binding = offline.parse_binding((gpon/'exemplo-onu.txt').read_bytes())
        rows = sample['leituras']

        def check(**changes):
            return offline.check_queues(dict(sample, **changes), sample['crc32'], *binding)

        self.assertEqual(check(), (dict(origem='simulacao', rotas=3, rota=2,
                                        leituras=6, supervisoes=1, ciclo_conferido=True,
                                        drenagem_conferida=True), []))
        more = [*rows[:-1], dict(rows[4], ns=rows[4]['ns'] + 1), rows[-1]]
        self.assertEqual(check(leituras=more)[0]['supervisoes'], 2)
        self.assertTrue(check(leituras=more)[0]['ciclo_conferido'])
        for i, row in enumerate(rows):
            for name, value in row.items():
                if name == 'fase':
                    continue
                changed = not value if type(value) is bool else value + 1
                if name == 'ns':
                    changed = rows[i-1]['ns']
                for replacement in (None, changed):
                    with self.subTest(phase=i, field=name, replacement=replacement):
                        copy = [*rows]
                        copy[i] = dict(row, **{name: replacement})
                        result, issues = check(leituras=copy)
                        if name in ('rx_ocioso', 'tx_ocioso') and row['rx_ativo'] and replacement is not None:
                            self.assertEqual(issues, [])
                            self.assertTrue(result['drenagem_conferida'])
                            continue
                        self.assertTrue(issues)
                        self.assertIsNone(result['rota'])
                        self.assertFalse(result['ciclo_conferido'])
                        self.assertFalse(result['drenagem_conferida'])
            self.assertTrue(check(leituras=rows[:i] + rows[i+1:])[1])
            copy = [*rows]
            copy[i], copy[i-1] = copy[i-1], copy[i]
            self.assertTrue(check(leituras=copy)[1])
            copy = [*rows]
            copy[i] = dict(row, fase='publicacao' if i != 3 else 'conferencia')
            self.assertTrue(check(leituras=copy)[1])

    def test_queue_drain_and_legacy_cycle(self):
        gpon = firmware.HERE/'gpon'
        doc = json.loads((gpon/'exemplo-filas.json').read_bytes())
        binding = offline.parse_binding((gpon/'exemplo-onu.txt').read_bytes())
        def check(rows, version='v3'):
            return offline.check_queues(dict(doc, formato=version, leituras=rows), doc['crc32'], *binding)
        idle = ('rx_ocioso', 'tx_ocioso')
        rows = doc['leituras']
        old = [{k: v for k, v in row.items() if k not in idle} for row in rows]
        result, issues = check(old, 'v2')
        self.assertEqual(issues, [])
        self.assertTrue(result['ciclo_conferido'])
        self.assertFalse(result['drenagem_conferida'])
        for mixed, version in ((rows, 'v2'), (old, 'v3')):
            with self.assertRaises(ValueError):
                check(mixed, version)
        for i, row in enumerate(rows):
            for rx in (False, True):
                for tx in (False, True):
                    altered = rows.copy()
                    altered[i] = dict(row, rx_ocioso=rx, tx_ocioso=tx)
                    result, issues = check(altered)
                    allowed = row['rx_ativo'] or (rx and tx)
                    self.assertEqual(not issues, allowed)
                    self.assertEqual(result['drenagem_conferida'], allowed)
            for field in idle:
                for invalid in (0, 1, 'false', []):
                    altered = rows.copy()
                    altered[i] = dict(row, **{field: invalid})
                    with self.assertRaises(ValueError):
                        check(altered)

    def test_queue_cycle_selects_from_request(self):
        gpon = firmware.HERE/'gpon'
        sample = json.loads((gpon/'exemplo-filas.json').read_bytes())
        binding = offline.parse_binding((gpon/'exemplo-onu.txt').read_bytes())
        def check(**changes):
            return offline.check_queues(dict(sample, **changes), sample['crc32'], *binding)
        for name, value in sample['oferta'].items():
            for replacement in (None, value + 1):
                with self.subTest(field=name, replacement=replacement):
                    self.assertTrue(check(oferta=dict(sample['oferta'], **{name: replacement}))[1])
        alternate = dict(sid_rx=57, sid_tx=88)
        rows = [dict(row, **alternate) for row in sample['leituras']]
        offer = dict(sample['oferta'], **alternate)
        self.assertTrue(check(leituras=rows)[1])
        self.assertTrue(check(oferta=offer)[1])
        self.assertEqual(check(oferta=offer, leituras=rows)[0]['rota'], 3)
        self.assertTrue(check(slot_omcc=17)[1])
        self.assertTrue(check(rotas=sample['rotas'] + [dict(sample['rotas'][1], slot=12)])[1])
        for change in (dict(formato='v4'), dict(origem='qemu'), dict(leituras={}),
                       dict(oferta=None), dict(oferta=dict(offer, gem=True)),
                       dict(oferta=dict(offer, generation=0)), dict(oferta=dict(offer, slot=17)),
                       dict(leituras=[dict(rows[0], fase='desconhecida')]),
                       dict(leituras=[dict(rows[0], ns=1 << 64)]),
                       dict(leituras=[dict(rows[0], ns=True)]),
                       dict(leituras=[dict(rows[0], rx_ativo=0)])):
            with self.assertRaises(ValueError):
                check(**change)

    def test_queue_cli(self):
        gpon = firmware.HERE/'gpon'
        sample = (gpon/'exemplo-filas.json').read_bytes()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'queues'
            cmd = ['python3', '-B', str(firmware.HERE/'offline.py'), '--filas', path, '--json']
            self.assertEqual(subprocess.run(cmd, capture_output=True).returncode, 2)
            cmd += ['--olt', gpon/'exemplo-olt.json', '--onu', gpon/'exemplo-onu.txt', '--wan', gpon/'exemplo-wan.txt']
            for raw, code in ((sample, 0), (json.dumps(self.legacy_queue_sample()).encode(), 0),
                              (sample.replace(b'"generation": 9', b'"generation": 1'), 1),
                              (sample.replace(b'"rx_ocioso": true', b'"rx_ocioso": false', 1), 1),
                              (sample.replace(b'"tx_ocioso": true', b'"tx_ocioso": null', 1), 1),
                              (sample.replace(b'"tx_ocioso": true', b'"tx_ocioso": 1', 1), 2),
                              (sample.replace(b'"fase": "parada"', b'"fase": "reserva"'), 1),
                              (sample.replace(b'{', b'{"origem":"private-record",', 1), 2)):
                path.write_bytes(raw)
                res = subprocess.run(cmd, capture_output=True)
                self.assertEqual(res.returncode, code, res.stderr)
                self.assertNotIn(b'private-record', res.stdout + res.stderr)
                if code != 2:
                    result = json.loads(res.stdout)
                    self.assertFalse(result['ensaio_fisico'])
                    self.assertTrue(result['wan_incluida'])
                    self.assertEqual(bool(result['divergencias']), bool(code))

    def test_idle_controls_and_kernel(self):
        case = json.loads((firmware.HERE/'gpon/exemplo-amostras.json').read_bytes())
        def check(doc):
            return offline.idle_readings(doc, case['crc32'], case['kernel_antes'])[1]
        self.assertEqual(check(case), [])
        for key, value in (('crc32', '00000000'), ('kernel_antes', '0'*64),
                           ('kernel_depois', None), ('mesma_inicializacao', False), ('luci', None)):
            self.assertTrue(check(dict(case, **{key: value})))
        for key in case['luci']:
            panel = dict(case['luci'], **{key: 'Sem leitura'})
            self.assertTrue(check(dict(case, luci=panel)))
        for index in range(3):
            for key, value in (('perfil', 'invalid'), ('modo', '0x08'), ('rst_done', 1),
                               ('soft_rst', 1), ('clock_stop', 1), ('override125', 0),
                               ('burst_override', 0), ('perfil', None)):
                rows = case['amostras'].copy()
                rows[index] = dict(rows[index], **{key: value})
                self.assertTrue(check(dict(case, amostras=rows)))
        for bits in range(8):
            flags = {key: bits >> i & 1 for i, key in enumerate(offline.BITS)}
            labels = ('parada de clock selecionada', 'override de 125 MHz', 'override de rajada')
            controls = ', '.join(v for i, v in enumerate(labels) if bits & (1 << i))
            panel = dict(case['luci'], controles=controls or 'Sem parada ou override selecionado')
            self.assertEqual(check(dict(case, luci=panel, amostras=[
                dict(row, **flags) for row in case['amostras']])), [])

    def test_return_comparison(self):
        case = json.loads((firmware.HERE/'gpon/exemplo-retorno.json').read_bytes())
        def check(doc):
            return offline.check_return(doc, case['ram']['crc32'])[1]
        self.assertFalse(check(case))
        for key in ('inicio_automatico', 'sem_nova_carga', 'perfil_preservado'):
            self.assertTrue(check(dict(case, **{key: False})))
        for phase in ('antes', 'ram', 'depois'):
            for key, value in (('crc32', 'ffffffff'), ('modo', 'bench'), ('perfil_integro', False),
                               ('luci', None), ('porta', 'lan1'), ('respostas', 2), ('vlans', [202])):
                self.assertTrue(check(dict(case, **{phase: dict(case[phase], **{key: value})})))
        before = dict(case['antes'], vlans=[202, 600])
        self.assertTrue(check(dict(case, antes=before)))
        self.assertFalse(check(dict(case, antes=before, depois=dict(before, vlans=[600, 202]))))

    def test_bench_record_rejects_unknown_fields_and_wrong_types(self):
        case = json.loads((firmware.HERE/'gpon/exemplo-amostras.json').read_bytes())
        rows = case['amostras']
        for bad in (dict(case, amostras=rows[:2]), dict(case, amostras=[dict(rows[0], rst_done=False)]*3),
                    dict(case, luci=dict(case['luci'], mac='')), dict(case, mesma_inicializacao=1),
                    dict(case, raw=''), dict(case, kernel_depois=['a'])):
            with self.assertRaises(ValueError):
                offline.idle_readings(bad, case['crc32'], case['kernel_antes'])
        case = json.loads((firmware.HERE/'gpon/exemplo-retorno.json').read_bytes())
        for key, value in (('vlans', [600, 600]), ('vlans', [4084]), ('vlans', [True]),
                           ('perfil_integro', 1), ('respostas', True), ('serial', '')):
            with self.assertRaises(ValueError):
                offline.check_return(dict(case, antes=dict(case['antes'], **{key: value})), case['ram']['crc32'])

    def test_bench_record_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'record'
            for name in ('amostras', 'retorno'):
                example = (firmware.HERE/f'gpon/exemplo-{name}.json').read_bytes()
                cmd = ['python3', '-B', str(firmware.HERE/'offline.py'), '--'+name, str(path), '--json']
                for raw, status in ((example, 0), (example.replace(b'true', b'null', 1), 1),
                                    (example.replace(b'{', b'{"origem":"private-input",', 1), 2)):
                    path.write_bytes(raw)
                    res = subprocess.run(cmd, capture_output=True)
                    self.assertEqual(res.returncode, status, res.stderr)
                    self.assertNotIn(b'private-input', res.stdout+res.stderr)
                    if status != 2:
                        self.assertFalse(json.loads(res.stdout)['ensaio_fisico'])

    def test_optical_measurements(self):
        case = json.loads((firmware.HERE/'gpon/exemplo-medicoes.json').read_bytes())
        crc = case['crc32']
        info, issues = offline.check_measurements(case, crc)
        self.assertEqual(info, {'origem': 'simulacao', 'rx_erro_max_db': '0.3', 'tx_erro_max_db': '0.2'})
        self.assertEqual(issues, [])
        for field, value in (('crc32', '00000000'), ('atenuacao_db', None),
                             ('los', [False, False, False]), ('los', [None, True, False]),
                             ('medidor_rajadas', False), ('medidor_rajadas', None)):
            self.assertTrue(offline.check_measurements(dict(case, **{field: value}), crc)[1])
        for key in ('rx', 'tx'):
            for field in case[key]:
                modified = dict(case, **{key: dict(case[key], **{field: None})})
                self.assertTrue(offline.check_measurements(modified, crc)[1])

    def test_optical_limits(self):
        case = json.loads((firmware.HERE/'gpon/exemplo-medicoes.json').read_bytes())
        for side, reference, ok in (('rx', '-27.9', True), ('rx', '-27.901', False),
                                    ('rx', '-8.101', True), ('rx', '-8.100', False),
                                    ('tx', '1.6', True), ('tx', '1.599', False),
                                    ('tx', '4.9', True), ('tx', '4.901', False)):
            report = dict(case)
            report[side] = dict(case[side], referencia_dbm=reference, incerteza_db='0.1',
                                onu_dbm=reference, tolerancia_db='0.1')
            with self.subTest(side=side, reference=reference):
                self.assertEqual(not offline.check_measurements(report, case['crc32'])[1], ok)
        case['rx']['tolerancia_db'] = '0.299'
        self.assertIn('Desvio', offline.check_measurements(case, case['crc32'])[1][0])
        case['rx'].update(referencia_dbm='-8', onu_dbm=None)
        self.assertEqual(len(offline.check_measurements(case, case['crc32'])[1]), 2)

    def test_optical_malformed(self):
        case = json.loads((firmware.HERE/'gpon/exemplo-medicoes.json').read_bytes())
        for change in ({'origem': 'undefined'}, {'atenuacao_db': '-1'}, {'los': [0, 1, 0]},
                       {'medidor_rajadas': 1}, {'los': [False]}, {'crc32': 'unexpected'},
                       {'tx': dict(case['tx'], secret='private')}, {'medidor': 'id'}):
            with self.assertRaises(ValueError):
                offline.check_measurements(dict(case, **change), case['crc32'])
        for value in (True, -1, 'NaN', '0E2', '1.0000', '2,5', ' 0.5', '-0.1', ''):
            with self.assertRaises(ValueError):
                offline.check_measurements(dict(case, rx=dict(case['rx'], incerteza_db=value)), case['crc32'])

    def test_optical_cli(self):
        case = (firmware.HERE/'gpon/exemplo-medicoes.json').read_bytes()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'optical'
            cmd = ['python3', '-B', str(firmware.HERE/'offline.py'), '--medicoes', str(path), '--json']
            for raw, code in ((case, 0), (case.replace(b'-19.4', b'-8.1'), 1),
                              (case.replace(b'{', b'{"crc32":"11111111",', 1), 2)):
                path.write_bytes(raw)
                r = subprocess.run(cmd, capture_output=True)
                self.assertEqual(r.returncode, code, r.stderr)
                if code != 2:
                    result = json.loads(r.stdout)
                    self.assertEqual(result['medicoes']['origem'], 'simulacao')
                    self.assertFalse(result['ensaio_fisico'])
                    self.assertEqual(bool(result['divergencias']), bool(code))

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
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', firmware.HERE/'gpon',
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
        p = json.loads((firmware.HERE/'gpon/exemplo-perfil-omci.json').read_bytes())
        self.assertEqual(offline.check_profile(p), ({'inventario': 'estendido', 'pedidos': 13}, []))
        rows = p['solicitacoes']
        for idx, changes, expected in (
                (0, {'classe': 256}, 'exige classe 2'),
                (2, {'classe': 999}, 'Classe sem implementação'),
                (3, {'instancia': 2}, 'Instância fora do perfil'),
                (4, {'operacao': 'set'}, 'Atributos incompatíveis'),
                (5, {'formato': 'basico'}, 'excede 25'),
                (6, {'mascara': 'ffff'}, '20ff'),
                (8, {'mascara': 'c000'}, '4000'),
                (9, {'instancia': p['ctp'] + 1}, 'Instância fora do perfil'),
                (10, {'classe': 7}, 'Operação indisponível')):
            _, errors = offline.check_profile(dict(p, solicitacoes=[dict(rows[idx], **changes)]))
            self.assertIn(expected, ' '.join(errors))
        self.assertIn('requer GEM', offline.check_profile(dict(p, ctp=None))[1][0])
        self.assertIn('estendido indisponível', ' '.join(offline.check_profile(dict(p, inventario='basico'))[1]))
        minimal = dict(p, inventario='ausente')
        self.assertIn('Inventário da placa necessário', ' '.join(offline.check_profile(minimal)[1]))
        request = dict(rows[5], formato='basico', mascara='a000')
        self.assertFalse(offline.check_profile(dict(minimal, solicitacoes=[request]))[1])
        self.assertTrue(offline.check_profile(dict(minimal, solicitacoes=[dict(request, mascara='4000')]))[1])

    def test_omci_sequence_inventory(self):
        profile = json.loads((firmware.HERE/'gpon/exemplo-sequencia-omci.json').read_bytes())
        result, issues = offline.check_sequence(profile)
        self.assertFalse(issues)
        self.assertEqual(result['pedidos'], 42)
        self.assertEqual([(r['linhas'], r['lidas']) for r in result['leituras_mib']], [(10, 10), (11, 11)])
        self.assertEqual(result['sequencia'][20]['classes_dinamicas'], [266, 268, 272])
        self.assertEqual(result['sequencia'][-1]['classes_dinamicas'], [])
        upload, first = profile['solicitacoes'][:2]
        minimal = dict(profile, inventario='ausente', ctp=None, gal=None, iw=None, solicitacoes=[upload, first])
        result, issues = offline.check_sequence(minimal)
        self.assertFalse(issues)
        self.assertEqual(result['leituras_mib'], [dict(formato='basico', pedido=1, linhas=4, lidas=1)])

    def test_omci_sequence_rejected_changes_do_not_commit(self):
        profile = json.loads((firmware.HERE/'gpon/exemplo-perfil-omci.json').read_bytes())
        ctp, gal, iw, get = profile['solicitacoes'][-4:]
        delete = dict(ctp, operacao='delete')
        rows = [iw, get, ctp, gal, iw, ctp, delete, get]
        result, issues = offline.check_sequence(dict(profile, solicitacoes=rows))
        self.assertEqual(len(issues), 4)
        self.assertEqual([r['pedido'] for r in result['sequencia'] if not r['coerente']], [1, 2, 6, 7])
        self.assertEqual(result['sequencia'][0]['classes_dinamicas'], [])
        self.assertEqual(result['sequencia'][-1]['classes_dinamicas'], [266, 268, 272])
        invalid = dict(get, mascara='ffff')
        result, issues = offline.check_sequence(dict(profile, solicitacoes=[ctp, invalid]))
        self.assertTrue(issues)
        self.assertEqual(result['sequencia'], [])

    def test_omci_sequence_snapshot(self):
        profile = json.loads((firmware.HERE/'gpon/exemplo-perfil-omci.json').read_bytes())
        start, read = profile['solicitacoes'][:2]
        ctp = profile['solicitacoes'][-4]
        rows = [ctp, start, dict(ctp, operacao='delete'), dict(read, formato='estendido'),
                *([read] * 5), dict(start, operacao='mib_reset'), read]
        result, issues = offline.check_sequence(dict(profile, solicitacoes=rows))
        self.assertEqual(len(issues), 2)
        self.assertEqual(result['sequencia'][8]['linha'],
                         dict(classe=268, instancia=325, mascara='fa80', indice=4))
        self.assertEqual(result['leituras_mib'][0]['lidas'], 5)

    def test_omci_sequence_cli(self):
        profile = json.loads((firmware.HERE/'gpon/exemplo-sequencia-omci.json').read_bytes())
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'profile'
            cmd = ['python3', '-B', firmware.HERE/'offline.py', '--sequencia-omci', path, '--json']
            for data, options, code in ((profile, [], 0),
                                        (dict(profile, solicitacoes=profile['solicitacoes'][1:]), [], 1),
                                        (dict(profile, unexpected='PRIVATE_VALUE'), [], 2),
                                        (profile, ['--perfil-omci', path], 2)):
                path.write_text(json.dumps(data))
                run = subprocess.run([*cmd, *options], capture_output=True)
                self.assertEqual(run.returncode, code, run.stderr)
                self.assertNotIn(b'PRIVATE_VALUE', run.stdout + run.stderr)
                if code != 2:
                    output = json.loads(run.stdout)
                    self.assertFalse(output['ensaio_fisico'])
                    self.assertEqual(len(output['perfil_omci']['sequencia']), len(data['solicitacoes']))
                    self.assertEqual(bool(output['divergencias']), bool(code))

    def test_omci_malformed(self):
        p = json.loads((firmware.HERE/'gpon/exemplo-perfil-omci.json').read_bytes())
        row = p['solicitacoes'][2]
        for change in ({'classe': True}, {'instancia': 65536}, {'mascara': '0x80'},
                       {'mascara': '0000'}, {'mascara': 16384}, {'operacao': 'delete'},
                       {'operacao': 'other'}, {'formato': 10}, {'payload': 'private'}):
            with self.assertRaises(ValueError):
                offline.check_profile(dict(p, solicitacoes=[dict(row, **change)]))
        for change in ({'solicitacoes': []}, {'inventario': 1}, {'perfil_omci': 'v2'}, {'tcont': False},
                       {'gal': 0}, {'ctp': -1}, {'iw': 0}, {'secret': 'private'}):
            with self.assertRaises(ValueError):
                offline.check_profile(dict(p, **change))

    def test_omci_cli(self):
        data = (firmware.HERE/'gpon/exemplo-perfil-omci.json').read_bytes()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'profile'
            cmd = ['python3', '-B', str(firmware.HERE/'offline.py'), '--perfil-omci', str(path), '--json']
            for raw, code in ((data, 0), (data.replace(b'estendido', b'basico', 1), 1),
                              (data.replace(b'{', b'{"gal":6,', 1), 2),
                              (data.replace(b'{', b'{"secret":"private",', 1), 2)):
                path.write_bytes(raw)
                r = subprocess.run(cmd, capture_output=True)
                self.assertEqual(r.returncode, code, r.stderr)
                self.assertNotIn(b'private', r.stdout + r.stderr)
                if code != 2:
                    result = json.loads(r.stdout)
                    self.assertFalse(result['ensaio_fisico'])
                    self.assertEqual(bool(result['divergencias']), bool(code))
            for other in ('--olt', '--recuperacao', '--comparar', '--wan'):
                r = subprocess.run(cmd + [other, str(path)], capture_output=True)
                self.assertEqual(r.returncode, 2)
                self.assertIn(b'usage:', r.stderr)

    def setUp(self):
        self.example = (firmware.HERE/'gpon/exemplo-servico.json').read_bytes()
        self.pair = json.loads(self.example)
        self.olt = (firmware.HERE/'gpon/exemplo-olt.json').read_bytes()
        self.onu = (firmware.HERE/'gpon/exemplo-onu.txt').read_bytes()
        self.wan = (firmware.HERE/'gpon/exemplo-wan.txt').read_bytes()
        self.recovery = (firmware.HERE/'gpon/exemplo-recuperacao.json').read_bytes()

    def test_recovery(self):
        for cause, label in offline.CAUSES.items():
            raw = self.recovery.replace(b'signal', cause.encode())
            trial = json.loads(raw)
            summary, errors = offline.compare_recovery(raw, trial['crc32'])
            self.assertEqual(errors, [])
            self.assertEqual(summary['motivo'], label)
            self.assertEqual(summary['antes'], dict(epoch=2, revision=4, generation=9))
            self.assertEqual(summary['depois'], dict(epoch=3, revision=4, generation=10))
            # A revision can restart at a smaller value after a new activation.
            trial['depois']['onu'] = trial['depois']['onu'].replace('revision=4', 'revision=1')
            self.assertFalse(offline.compare_recovery(json.dumps(trial), trial['crc32'])[1])

    def test_management_recovery(self):
        trial = json.loads(self.recovery)
        counts = offline.compare_recovery(self.recovery, trial['crc32'])[0]['gerenciamento']
        self.assertEqual(counts['ate_falha'], dict(rx=0, tx=0))
        self.assertEqual(counts['retomada'], dict(rx=5, tx=5))
        self.assertFalse(any(counts['eventos'].values()))
        # A physical record has its own traffic pattern. Polled GTC events
        # need not imply either a DMA recovery or an IRQ fault.
        trial['depois']['dma'] = trial['depois']['dma'].replace('recovered=0', 'recovered=2')
        summary, issues = offline.compare_recovery(json.dumps(trial), trial['crc32'])
        self.assertFalse(issues)
        self.assertEqual(summary['gerenciamento']['eventos']['recovered'], 2)
        self.assertFalse(summary['gerenciamento']['eventos']['irq_faults'])

    def test_saturated_management_counters(self):
        for group in ('dma', 'gtc'):
            for key in offline.COUNTERS[group]:
                trial = json.loads(self.recovery)
                row = trial['depois']
                row[group] = ' '.join(f'{key}=4294967295' if t.startswith(key + '=') else t
                                      for t in row[group].split())
                issues = offline.compare_recovery(json.dumps(trial), trial['crc32'])[1]
                self.assertIn(f'Contador saturado em {group}.{key}', issues)
        trial = json.loads(self.recovery)
        trial['antes']['guard'] = 'guard=running last=signal phase=5 trips=4294967294'
        for phase in ('durante', 'depois'):
            trial[phase]['guard'] = trial[phase]['guard'].replace('trips=1', 'trips=4294967295')
        self.assertIn('Contador de proteção saturado',
                      offline.compare_recovery(json.dumps(trial), trial['crc32'])[1])

    def test_recovery_data_versions(self):
        trial = json.loads(self.recovery)
        summary, errors = offline.compare_recovery(self.recovery, trial['crc32'])
        self.assertEqual(summary['pendentes_na_falha'], 1)
        self.assertFalse(errors)
        self.assertEqual(summary['descartes_sem_servico'], 1)
        for phase in offline.PHASES:
            trial[phase].pop('ingress')
            with self.assertRaises(ValueError):
                offline.compare_recovery(json.dumps(trial), trial['crc32'])
        trial['recuperacao'] = 'v2'
        summary, errors = offline.compare_recovery(json.dumps(trial), trial['crc32'])
        self.assertNotIn('descartes_sem_servico', summary)
        self.assertEqual(summary['pendentes_na_falha'], 1)
        self.assertFalse(errors)
        for phase in offline.PHASES:
            trial[phase].pop('data')
            with self.assertRaises(ValueError):
                offline.compare_recovery(json.dumps(trial), trial['crc32'])
        trial['recuperacao'] = 'v1'
        summary, errors = offline.compare_recovery(json.dumps(trial), trial['crc32'])
        self.assertNotIn('pendentes_na_falha', summary)
        self.assertFalse(errors)
        for old, new in [(b'"v3"', b'"v1"'), (b'"v3"', b'"v2"'), (b'"v3"', b'"v4"'),
                         (b'"v3"', b'[]'), (b'data=v1', b'data=v2'),
                         (b'ingress=v1', b'ingress=v2'), (b'accepted=15', b'accepted=015'),
                         (b'inactive=1', b'inactive=4294967296'), (b'rejected=3', b'stale=3'),
                         (b'posted=19', b'posted=019'), (b'faults=0', b'faults=4294967296'),
                         (b'pending=1', b'pending=2048'), (b'busy=0', b'busy=0 EXEMPLO'),
                         (b'completed=19', b'posted=19')]:
            with self.subTest(new=new), self.assertRaises(ValueError):
                offline.compare_recovery(self.recovery.replace(old, new), trial['crc32'])

    def test_recovery_wan(self):
        raw = (firmware.HERE/'gpon/exemplo-recuperacao-wan.json').read_bytes()
        crc = json.loads(raw)['crc32']
        summary, errors = offline.compare_recovery(raw, crc)
        self.assertFalse(errors)
        self.assertEqual(summary['ipv4_na_falha'], 1)
        # A client can have removed the entire lease before the outage sample.
        clean = raw.replace(b'ipv4=1 stale=1', b'ipv4=0 stale=0')
        summary, errors = offline.compare_recovery(clean, crc)
        self.assertFalse(errors)
        self.assertEqual(summary['ipv4_na_falha'], 0)
        for phase, field, old, new, issue in (
                ('antes', 'wan', 'generation=9', 'generation=10', 'Geração'),
                ('antes', 'wan', 'carrier=1', 'carrier=0', 'inativa'),
                ('durante', 'wan', 'generation=0', 'generation=9', 'ainda ativa'),
                ('durante', 'wan', 'stale=1', 'stale=0', 'residual'),
                ('durante', 'wan', 'ipv4=1', 'ipv4=2', 'residual'),
                ('depois', 'wan', 'generation=10', 'generation=9', 'pausa'),
                ('depois', 'wan', 'ipv4=0', 'ipv4=1', 'pausa'),
                ('depois', 'wan', 'up=0', 'up=1', 'pausa'),
                ('depois', 'wan_ativa', 'generation=10', 'generation=9', 'Geração'),
                ('depois', 'wan_ativa', 'ipv4=1', 'ipv4=0', 'sem endereço'),
                ('depois', 'wan_ativa', 'ifindex=6', 'ifindex=8', 'mudou')):
            with self.subTest(phase=phase, change=new):
                trial = json.loads(raw)
                trial[phase][field] = trial[phase][field].replace(old, new)
                issues = offline.compare_recovery(json.dumps(trial), crc)[1]
                self.assertTrue(any(issue in s for s in issues), issues)

    def test_recovery_wan_schema(self):
        raw = (firmware.HERE/'gpon/exemplo-recuperacao-wan.json').read_bytes()
        crc = json.loads(raw)['crc32']
        for bad in (raw.replace(b'"v4"', b'"v3"'), raw.replace(b'"wan_ativa"', b'"wan"'),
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
                ('depois', 'accepted=16', 'accepted=17', 'Atividade de RX'),
                ('antes', 'stale=2', 'stale=3', 'regressivo em ingress.stale'),
                ('depois', 'inactive=1', 'inactive=0', 'regressivo em ingress.inactive'),
                ('depois', 'rejected=3', 'rejected=4294967295', 'saturado')]:
            trial = json.loads(self.recovery)
            trial[phase]['ingress'] = trial[phase]['ingress'].replace(old, new)
            with self.subTest(phase=phase, change=new):
                errors = offline.compare_recovery(json.dumps(trial), trial['crc32'])[1]
                self.assertTrue(any(label in e for e in errors), errors)
        # A quiet outage can have zero arrivals. OMCI stale counters
        # must be checked independently of their Ethernet counterparts.
        trial = json.loads(self.recovery)
        for phase in ('durante', 'depois'):
            trial[phase]['ingress'] = trial['antes']['ingress']
        summary, errors = offline.compare_recovery(json.dumps(trial), trial['crc32'])
        self.assertFalse(errors)
        self.assertEqual(summary['descartes_sem_servico'], 0)
        trial['antes']['dma'] = trial['antes']['dma'].replace('stale=0', 'stale=3')
        self.assertIn('Contador regressivo em stale',
                      offline.compare_recovery(json.dumps(trial), trial['crc32'])[1])

    def test_recovery_data_accounting(self):
        for phase, old, new, label in [
                ('depois', 'completed=19 discarded=1', 'completed=20 discarded=0', 'Atividade de TX'),
                ('depois', 'discarded=1 pending=0', 'discarded=0 pending=1', 'sem descarte'),
                ('depois', 'faults=0', 'faults=2', 'Falha de DMA'),
                ('antes', 'busy=0', 'busy=1', 'regressivo em busy'),
                ('durante', 'posted=20', 'posted=19', 'Saldo incoerente'),
                ('depois', 'busy=0', 'busy=4294967295', 'saturado')]:
            trial = json.loads(self.recovery)
            trial[phase]['data'] = trial[phase]['data'].replace(old, new)
            with self.subTest(phase=phase, change=new):
                errors = offline.compare_recovery(json.dumps(trial), trial['crc32'])[1]
                self.assertTrue(any(label in e for e in errors), errors)
        # A fully drained queue before the outage also permits a fresh grant.
        trial = json.loads(self.recovery)
        for phase in ('durante', 'depois'):
            trial[phase]['data'] = trial['antes']['data']
        summary, errors = offline.compare_recovery(json.dumps(trial), trial['crc32'])
        self.assertEqual(summary['pendentes_na_falha'], 0)
        self.assertFalse(errors)

    def test_recovery_inconsistent(self):
        for phase, field, old, new, label in (
                ('depois', 'onu', 'epoch=3', 'epoch=2', 'epoch'),
                ('depois', 'onu', 'generation=10', 'generation=8', 'generation'),
                ('depois', 'onu', 'criptografado=0', 'criptografado=?', 'sem confirmação'),
                ('antes', 'onu', 'fila_ds=35', 'fila_ds=36', 'Antes · Divergência em fila_ds'),
                ('durante', 'onu', 'binding=unavailable', self.onu.decode().strip(), 'ainda ativo'),
                ('depois', 'guard', 'last=signal', 'last=supply', 'Proteção'),
                ('durante', 'guard', 'phase=5', 'phase=2', 'Proteção'),
                ('durante', 'guard', 'idle', 'blocked', 'Proteção'),
                ('depois', 'guard', 'trips=1', 'trips=2', 'Proteção'),
                ('depois', 'gtc', 'o5=2', 'o5=1', 'Histórico de O5'),
                ('antes', 'gtc', 'polled=0', 'polled=1', 'regressivo'),
                ('antes', 'dma', 'stale=0', 'stale=1', 'regressivo'),
                ('depois', 'dma', 'rx=13', 'rx=8', 'RX e TX'),
                ('depois', 'dma', 'tx=13', 'tx=8', 'RX e TX')):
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
                         (b'guard=idle', b'guard=idle\n'), (b'"dma":', b'"senha": "EXEMPLO", "dma":'),
                         (b'"antes":', b'"antes": {}, "antes":'), (b'"durante":', b'"perda":'),
                         (b'"motivo": "signal"', b'"motivo": []'),
                         (b'guard=running', b'guard=running serial=EXEMPLO')):
            raw = self.recovery.replace(old, new)
            self.assertNotEqual(self.recovery, raw)
            with self.subTest(new=new), self.assertRaises(ValueError):
                offline.compare_recovery(raw, 'ffffffff')

    def test_recovery_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            sample = Path(tmp)/'trial.json'
            command = ['python3', '-B', str(firmware.HERE/'offline.py'), '--json', '--recuperacao', str(sample)]
            trial = json.loads(self.recovery)
            trial['crc32'] = offline.report()['crc32']
            raw = json.dumps(trial).encode()
            for args, body, code in [([], raw, 0), ([], raw.replace(b'epoch=3', b'epoch=1'), 1),
                                     ([], raw.replace(b'idle', b'EXEMPLO'), 2),
                                     (['--comparar', str(sample)], raw, 2),
                                     (['--olt', str(sample), '--onu', str(sample)], raw, 2)]:
                sample.write_bytes(body)
                result = subprocess.run(command + args, capture_output=True)
                self.assertEqual(result.returncode, code)
                for private in (b'EXEMPLO', b'32770', b'onu_id', b'binding=v1'):
                    self.assertNotIn(private, result.stdout + result.stderr)
                if code != 2:
                    report = json.loads(result.stdout)
                    self.assertFalse(report['ensaio_fisico'])
                    self.assertEqual(report['recuperacao']['motivo'], 'sinal')
                    self.assertEqual(len(report['divergencias']), code)

    def test_binding_limits(self):
        session, errors = offline.compare_capture(self.olt, self.onu)
        self.assertEqual(session, dict(epoch=2, revision=4, generation=9))
        self.assertEqual(errors, [])
        record = self.onu.replace(b'epoch=2', b'epoch=18446744073709551615')
        record = record.replace(b'revision=4', b'revision=4294967295').replace(b'basico', b'estendido')
        record = record.replace(b'202,303,600,4083', b'-').replace(b'criptografado=0', b'criptografado=1')
        expected = dict(json.loads(self.olt), omci='estendido', criptografado=True, vlans=[])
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
        self.assertEqual(issues(blocked), ['Reabertura bloqueada · IPv4 da sessão anterior'])
        for bad in (self.wan.replace(b' stale=0', b''), blocked.replace(b'ipv4=1', b'ipv4=0')):
            with self.assertRaises(ValueError):
                issues(bad)
        self.assertEqual(issues(inactive), ['IPv4 mantido com a VLAN inativa'])
        self.assertEqual(issues(inactive.replace(b'ipv4=1', b'ipv4=0')), ['VLAN 600 inativa'])
        self.assertEqual(issues(self.wan.replace(b'ipv4=1', b'ipv4=0')), ['VLAN 600 sem endereço IPv4'])
        self.assertEqual(issues(self.wan.replace(b'generation=9', b'generation=10')),
                         ['Geração da WAN diferente da concessão da ONU'])
        self.assertIn('Autorização da VLAN 600 divergente', issues(self.wan.replace(b'allowed=1', b'allowed=0')))
        absent = inactive.replace(b'ipv4=1', b'ipv4=0').replace(b'ifindex=6', b'ifindex=0')
        self.assertEqual(issues(absent), ['Interface da VLAN 600 ausente'])
        for old, new in [(b'v2', b'v1'), (b'v2', b'v3'), (b'600', b'601'), (b'stale=0', b'stale=1'),
                         (b'stale=0', b'stale=2'), (b'up=1', b'up=0'), (b'allowed=1', b'allowed=2'),
                         (b'ipv4=1', b'ipv4=01'), (b'ipv4=1', b'ipv4=4294967296'), (b'ifindex=6', b'ifindex=0'),
                         (b'ifindex=6', b'ifindex=2147483648'), (b'generation=9', b'generation=0')]:
            with self.subTest(new=new), self.assertRaises(ValueError):
                issues(self.wan.replace(old, new))
        for bad in (b'', self.wan * 2, self.wan + b' secret=EXEMPLO', b'\xff'):
            with self.assertRaises(ValueError):
                issues(bad)

    def test_wan_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            wan = Path(tmp)/'wan.txt'
            base = firmware.HERE/'gpon'
            cmd = ['python3', '-B', str(firmware.HERE/'offline.py'), '--json', '--wan', str(wan)]
            pair = ['--olt', str(base/'exemplo-olt.json'), '--onu', str(base/'exemplo-onu.txt')]
            for args, data, code in (([], self.wan, 2), (pair, self.wan, 0),
                                     (pair, self.wan.replace(b'ipv4=1', b'ipv4=0'), 1),
                                     (pair, self.wan + b'secret=EXEMPLO', 2)):
                wan.write_bytes(data)
                result = subprocess.run(cmd + args, capture_output=True)
                self.assertEqual(result.returncode, code)
                for private in (b'EXEMPLO', b'ifindex=', b'32770'):
                    self.assertNotIn(private, result.stdout + result.stderr)
                if code != 2:
                    report = json.loads(result.stdout)
                    self.assertTrue(report['wan_incluida'])
                    self.assertFalse(report['ensaio_fisico'])
                    self.assertEqual(len(report['divergencias']), code)

    def test_unknown_encryption(self):
        capture = self.onu.replace(b'criptografado=0', b'criptografado=?')
        for state in (False, True):
            expected = dict(json.loads(self.olt), criptografado=state, fila_ds=65)
            errors = offline.compare_capture(json.dumps(expected), capture)[1]
            self.assertEqual(errors, ['Criptografia da ONU sem confirmação', 'Divergência em fila_ds'])
        with self.assertRaises(ValueError):
            offline.compare_capture(self.olt.replace(b'false', b'null'), capture)

    def test_malformed_capture(self):
        for old, new in [(b'v1', b'v2'), (b'epoch=2', b'epoch=18446744073709551616'),
                         (b'revision=4', b'revision=0'), (b'generation=9', b'generation=4294967296'),
                         (b'gem=1724', b'gem=01724'), (b'gem=1724', b'gem=1724 gem=1724'),
                         (b'estado=5', b'estado=4'), (b'sem_tag=1', b'sem_tag=2'),
                         (b'202,303', b'303,202'), (b'202,303', b'303,303'),
                         (b'600', b'+600'), (b'basico', b'basico\x00')]:
            with self.subTest(new=new), self.assertRaises(ValueError):
                offline.parse_binding(self.onu.replace(old, new))
        for record in (b'binding=unavailable', self.onu * 2, self.onu + b' serial=EXEMPLO', b'\xff'):
            with self.assertRaises(ValueError):
                offline.parse_binding(record)

    def test_capture_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            olt, onu = Path(tmp)/'olt.json', Path(tmp)/'onu.txt'
            olt.write_bytes(self.olt)
            cmd = ['python3', '-B', str(firmware.HERE/'offline.py'), '--json', '--olt', str(olt)]
            for args, data, code in [([], self.onu, 2), (['--onu', str(onu)], self.onu, 0),
                    (['--onu', str(onu)], self.onu.replace(b'criptografado=0', b'criptografado=?'), 1),
                    (['--onu', str(onu)], self.onu + b'serial=EXEMPLO', 2),
                    (['--onu', str(onu)], b'X' * 65537, 2),
                    (['--onu', tmp], self.onu, 2), (['--onu', str(onu), '--comparar', str(olt)], self.onu, 2)]:
                onu.write_bytes(data)
                result = subprocess.run(cmd + args, capture_output=True)
                self.assertEqual(result.returncode, code)
                self.assertNotIn(b'EXEMPLO', result.stdout + result.stderr)
                if code != 2:
                    report = json.loads(result.stdout)
                    self.assertFalse(report['ensaio_fisico'])
                    self.assertEqual(report['sessao']['generation'], 9)
                    self.assertEqual(len(report['divergencias']), code)
                    self.assertNotIn(b'32770', result.stdout)

    def test_matching_records(self):
        self.assertEqual(offline.compare(self.example), [])
        for record in self.pair.values():
            record.update(omci='basico', sem_tag=False, vlans=list(range(4067, 4084)))
        self.assertEqual(offline.compare(json.dumps(self.pair)), [])
        for record in self.pair.values():
            record.update(sem_tag=True, vlans=[], alloc_id=record['onu_id'])
        self.assertEqual(offline.compare(json.dumps(self.pair)), [])

    def test_partial_differences(self):
        self.pair['onu'].update(estado=4, omci='basico', fila_us=14, criptografado=True, vlans=[600])
        issues = offline.compare(json.dumps(self.pair))
        self.assertIn('ONU fora de O5', issues)
        for name in ('estado', 'omci', 'fila_us', 'criptografado', 'vlans'):
            self.assertIn('Divergência em '+name, issues)
        self.assertNotIn('32770', str(issues))

    def test_invalid_on_both_sides(self):
        for change in (dict(estado=4), dict(alloc_id=41), dict(omcc_gem=1724), dict(vlans=[4084]),
                       dict(sem_tag=False, vlans=[]), dict(vlans=list(range(1,19)))):
            pair = json.loads(self.example)
            for record in pair.values():
                record.update(change)
            self.assertEqual(len(offline.compare(json.dumps(pair))), 2)

    def test_reject_sensitive_or_ambiguous_input(self):
        for change in (dict(senha='EXEMPLO'), dict(serial='EXEMPLO'), dict(vlans=[1,1]),
                       dict(estado=True), dict(gem=4096), dict(sem_tag=0), dict(fila_ds=None)):
            pair = json.loads(self.example)
            pair['olt'].update(change)
            with self.assertRaises(ValueError):
                offline.compare(json.dumps(pair))
        with self.assertRaises(ValueError):
            offline.compare(self.example.replace(b'"olt":', b'"olt": {}, "olt":'))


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
        self.assertEqual(original, dict(nos=64, propriedades=323, propriedades_initrd=0, bytes_identicos=True))
        start, end = (name.encode() for name in verify.INITRD)
        lo, hi = struct.pack('>I', 256), struct.pack('>I', 512)
        copy = self.extra((end, hi), (start, lo))
        result, issues = verify.compare_fdt(self.tree, copy)
        self.assertFalse(issues)
        self.assertEqual(result, dict(nos=64, propriedades=325, propriedades_initrd=2, bytes_identicos=False))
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
                        self.assertEqual(issues, [f'Propriedade ausente ou divergente · {path} · {key}'])
        _, issues = verify.tree_differences(nodes, {**nodes, '/DADO_LOCAL': {'secret': b'content'}})
        self.assertEqual(issues, ['Nós adicionais na árvore'])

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

    def test_cli_hides_local_fields(self):
        def run(data, *extra):
            with tempfile.TemporaryDirectory() as tmp:
                copy = Path(tmp)/'DADO_LOCAL.dtb'
                copy.write_bytes(data)
                result = subprocess.run(['python3', '-B', firmware.HERE/'offline.py', '--json', '--arvore',
                                         copy, *extra], capture_output=True)
                self.assertNotIn(b'DADO_LOCAL', result.stdout + result.stderr)
                return result
        raw = self.extra((b'DADO_LOCAL', b'DADO_LOCAL'))
        cmd = run(raw)
        self.assertEqual(cmd.returncode, 1)
        doc = json.loads(cmd.stdout)
        self.assertTrue(doc['divergencias'])
        self.assertFalse(doc['ensaio_fisico'])
        self.assertFalse(doc['arvore']['bytes_identicos'])
        self.assertEqual(run(raw[:-1]).returncode, 2)
        self.assertEqual(run(raw, '--retorno', 'other').returncode, 2)
        self.assertEqual(run(self.tree).returncode, 0)


class OfflineTests(unittest.TestCase):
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
                (cpu, 'ethernet', b'\0' * 4), (cpu, 'phy-mode', b'mii\0'),
                (cpu + '/fixed-link', 'speed', bytes.fromhex('00000064')),
                ('/soc/reset-controller@600', 'compatible', b'snps,dw-high-reset\0')):
            changed = dict(nodes)
            changed[path] = {**nodes[path], field: bad}
            with self.subTest(path=path, field=field), self.assertRaises(ValueError):
                verify.check_gmac(changed)

    def test_local_report(self):
        report = offline.report()
        self.assertFalse(report['ensaio_fisico'])
        self.assertEqual(report['sha256'], firmware.sha(firmware.IMAGE.read_bytes()))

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

    def test_built_image(self):
        firmware.verify()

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

    def test_wrong_board(self):
        original = firmware.TREE.read_bytes()
        with self.assertRaisesRegex(ValueError, 'board'):
            verify.verify_tree(original.replace(b'ubnt,uf-wifi\0', b'ubnt,xx-wifi\0'))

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
