"""Synthetic OLT planning, readback and archived traffic. No live device."""
from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
from io import StringIO
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

import olt_profile as plan

HERE = Path(__file__).resolve().parent
CRC = '21d1b9a1'
EXAMPLE = HERE/'exemplo-perfil-olt.json'
TABLE = plan.queue_profile.GUEST
load = plan.queue_profile.load


class ServiceIntervals(unittest.TestCase):
    def setUp(self):
        self.profile = load(EXAMPLE)
        self.scheduler = load(TABLE)
        self.record = load(HERE/'exemplo-serie-servico.json')
        self.rows = self.record['leituras']

    def check(self, changed=None):
        return plan.check_intervals(self.profile, CRC, self.scheduler, self.record, changed)

    def test_recovery_dynamic(self):
        result = self.check()
        self.assertFalse(result['divergencias'] or result['ausentes'] or result['ensaio_fisico'])
        self.assertEqual([r['sessao']['generation'] for r in result['intervalos']], [9, 10, 11])
        self.profile['atribuicoes']['onu_id'] = 42
        self.assertEqual(self.check()['divergencias'], ['Leitura 3 · OLT · onu_id fora do perfil'])

    def test_changed_plan(self):
        changed = deepcopy(self.profile)
        changed['servico'].update(sem_tag=False, vlans=[600], criptografado=True)
        for row in self.rows[1:]:
            row['olt']['servico'].update(sem_tag=False, vlans=[600], criptografado=True)
            row['motor'] = row['motor'].replace('encrypted=0', 'encrypted=1')
            for k in ('antes', 'depois'):
                row['onu'][k] = row['onu'][k].split('criptografado=')[0] + 'criptografado=1 sem_tag=0 vlans=600'
        self.assertTrue(self.check()['divergencias'])
        result = self.check(changed)
        self.assertFalse(result['divergencias'] or result['ausentes'])
        self.assertEqual([r['rota'] for r in result['intervalos']], [2, 1, 1])
        changed['olt']['porta'] = 'outra'
        self.assertTrue(self.check(changed)['divergencias'])

    def test_uncertainty_and_deadline(self):
        first = self.rows[0]
        for error, allowed in ((1000, True), (1001, False), (2**64-1, False)):
            first['olt']['erro_ns'] = error
            self.assertEqual(not self.check()['divergencias'], allowed)
        first['olt']['erro_ns'] = 0
        for limit in (499, 500, 501):
            self.record['limite_ns'] = limit
            self.assertEqual(not self.check()['divergencias'], limit == 501)
        for name, time in (('inicio_ns', 102001), ('fim_ns', 102499)):
            before = first['onu'][name]
            first['onu'][name] = time
            self.assertTrue(self.check()['divergencias'])
            first['onu'][name] = before

    def test_service_withdrawal(self):
        second = self.rows[1]
        for time in (105250, 199750, 203000):
            second['retirada']['ns'] = time
            self.assertTrue(self.check()['divergencias'])
        second['retirada'] = dict(ns=195000, onu=self.rows[0]['onu']['depois'])
        self.assertTrue(self.check()['divergencias'])
        second['retirada'] = None
        self.assertTrue(self.check()['ausentes'])

    def test_stale_session_even_when_all_readers_agree(self):
        for index, old, new in ((1, 'revision=6', 'revision=4'), (1, 'epoch=2', 'epoch=3'),
                                (1, 'generation=10', 'generation=9'), (2, 'epoch=3', 'epoch=2')):
            row = self.rows[index]
            self.rows[index] = json.loads(json.dumps(row).replace(old, new))
            self.assertTrue(self.check()['divergencias'])
            self.rows[index] = row

    def test_every_engine_field(self):
        row = self.rows[0]
        original = row['motor']
        for k, v in plan.gem_history.parse(original).items():
            if k in plan.gem_history.TIMES:
                continue
            row['motor'] = original.replace(f' {k}={v}', f' {k}={v+1}')
            self.assertTrue(self.check()['divergencias'], k)
        for item in ('', original + ' extra=0', original.replace('first=102100', 'first=102451'),
                     original.replace('last=102450', 'last=102501'), original.replace('sid_tx=87', 'sid_tx=128'),
                     original.replace('epoch=2', 'epoch=02'), original.replace('encrypted=0', 'encrypted=2')):
            row['motor'] = item
            with self.assertRaises(ValueError):
                self.check()

    def test_missing_observations(self):
        row = self.rows[1]
        for obj, key in ((row, 'motor'), (row['onu'], 'antes'), (row['onu'], 'depois'),
                         (row['olt'], 'servico'), (row['olt']['servico'], 'criptografado')):
            old, obj[key] = obj[key], None
            self.assertTrue(self.check()['ausentes'])
            obj[key] = old
        row['onu']['depois'] = row['onu']['antes'].replace('criptografado=0', 'criptografado=?')
        self.assertTrue(self.check()['divergencias'])
        row['onu']['depois'] = 'binding=unavailable'
        self.assertTrue(self.check()['ausentes'])

    def test_invalid_provenance_and_types(self):
        for obj, key, bad in ((self.record, 'origem', 'bancada'), (self.record, 'crc32', '12345678'),
                              (self.record, 'limite_ns', True), (self.scheduler, 'origem', 'bancada'),
                              (self.rows[1], 'evento', 'inicial'), (self.rows[1]['olt'], 'erro_ns', -1),
                              (self.rows[1]['onu'], 'inicio_ns', 0), (self.rows[1]['retirada'], 'ns', 1.5)):
            old, obj[key] = obj[key], bad
            with self.assertRaises(ValueError):
                self.check()
            obj[key] = old
        self.rows[0]['olt']['extra'] = 'privado'
        with self.assertRaisesRegex(ValueError, 'Campos inválidos'):
            self.check()


class Profile(unittest.TestCase):
    def setUp(self):
        self.profile = load(EXAMPLE)
        self.prep = dict(omci=load(HERE/'exemplo-perfil-omci.json'), scheduler=load(TABLE))
        self.capture = dict(olt=load(HERE/'exemplo-olt.json'), onu=(HERE/'exemplo-onu.txt').read_bytes(),
                            queues=load(HERE/'exemplo-filas.json'), wan=(HERE/'exemplo-wan.txt').read_bytes())
        self.run_data = dict(traffic=(HERE/'exemplo-trafego.json').read_bytes(),
                             series=(HERE.parent/f'QEMU-{CRC}.zip').read_bytes())

    def check(self, *, include_traffic=False, **changes):
        args = {**self.prep, **self.capture, **(self.run_data if include_traffic else {}), **changes}
        return plan.check(self.profile, CRC, **args)

    def issues(self, **changes):
        return ' '.join(self.check(**changes)['divergencias'])

    def test_blank_and_each_single_missing_field(self):
        blank = plan.check(load(HERE/'perfil-olt.json'), CRC)
        self.assertEqual(len(blank['ausentes']), 37)
        self.assertIsNone(blank['autenticacao_adicional'])
        for path in blank['ausentes']:
            doc = deepcopy(self.profile)
            group, _, key = path.rpartition('.')
            (doc[group] if group else doc)[key] = None
            answer = plan.check(doc, CRC, **self.prep)
            self.assertEqual(answer['ausentes'], [path])
            self.assertEqual(answer['etapa'], 'ficha')

    def test_strict_schema(self):
        for group, key, value in (('registro', 'cadastro_proprio', 1), ('olt', 'modelo', '\n'),
                                  ('registro', 'senha', 'nao-registre'), ('atribuicoes', 'onu_id', True),
                                  ('atribuicoes', 'alloc_id', 255), ('atribuicoes', 'gem', 'onu_id'),
                                  ('servico', 'vlans', [600, 600]), ('servico', 'vlans', [600, 3]),
                                  ('servico', 'vlans', [True]), ('servico', 'vlans', [4084]),
                                  ('servico', 'sid_rx', 128), ('metas', 'perda_max_ppm', 1000001),
                                  ('metas', 'subida_min_kbit_s', 1.5), ('acesso', 'vlan', -1)):
            doc = deepcopy(self.profile)
            doc[group][key] = value
            with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                plan.inspect_plan(doc, CRC)
        del self.profile['registro']['leitura_olt']
        with self.assertRaises(ValueError):
            self.check()

    def test_method_scope_and_labels(self):
        self.profile['olt']['modelo'] = 'rótulo reservado'
        for method, extra in [('somente_sn', False), ('sn_com_senha', True), ('outro', None)]:
            self.profile['registro']['metodo'] = method
            result = plan.check(self.profile, CRC)
            self.assertIs(result['autenticacao_adicional'], extra)
            self.assertEqual(bool(result['divergencias']), method == 'outro')
            self.assertNotIn('reservado', str(result))
        for flag in ('escopo_confirmado', 'cadastro_proprio', 'leitura_olt'):
            self.profile['registro'][flag] = False
            self.assertIn(flag, self.issues(include_traffic=True))

    def test_incompatible_profile_fields(self):
        self.profile.update(crc32='deadbeef')
        self.profile['atribuicoes']['gem'] = 427
        self.profile['servico'].update(gal='ausente', vlans=[], sem_tag=False,
                                       omci='estendido', inventario='basico')
        self.assertEqual(len(plan.inspect_plan(self.profile, CRC)[1]), 6)

    def test_no_partial_group(self):
        for changes in (dict(omci=None), dict(scheduler=None), dict(olt=None), dict(onu=None),
                        dict(queues=None), dict(traffic=b''), dict(series=b''), dict(wan=None, **self.run_data)):
            with self.assertRaises(ValueError):
                self.check(**changes)

    def test_planning_and_partial_upload(self):
        report = plan.check(self.profile, CRC, **self.prep)
        self.assertEqual(report['etapa'], 'planejamento')
        self.assertEqual(report['divergencias'], [])
        self.assertEqual(report['selecao'], dict(rota=2, fila_fisica_us=75, seletor_ds=2, slot=17, trafego=2))
        self.assertEqual(report['omci'], dict(pedidos=13, formato_ultima_alteracao='basico',
                         leituras_mib=[dict(pedido=1, formato='basico', linhas=10, lidas=1)]))
        self.assertFalse(report['ensaio_fisico'])

    def test_omci_reset_removes_objects_and_assignment(self):
        problems = self.issues(omci=load(HERE/'exemplo-sequencia-omci.json'))
        for name in ('T-CONT', '268', '266', '272'):
            self.assertIn(name, problems)

    def test_omci_ambiguous_set_and_known_absence(self):
        requests = self.prep['omci']['solicitacoes']
        requests.append(dict(requests[8], formato='estendido'))
        self.assertIn('efeito do Set', self.issues())
        del requests[10:]
        self.prep['omci'].update(gal=None, iw=None)
        self.assertIn('gal', self.issues())
        self.profile['servico'].update(gal='ausente', iw='ausente')
        self.assertFalse(self.issues())

    def test_unusable_schedulers(self):
        scheduler = self.prep['scheduler']
        for change in (dict(crc32='abcd1234'), dict(slot_omcc=17), dict(sid_omcc=57),
                       dict(rotas=scheduler['rotas'][:1]), dict(rotas=scheduler['rotas']*2)):
            self.assertIn('Agendador', self.issues(scheduler=dict(scheduler, **change)))
        scheduler['rotas'][2]['seletor_ds'] = 4
        self.assertIn('Agendador', self.issues())

    def test_another_valid_offer_is_not_the_planned_route(self):
        queues = self.capture['queues']
        for row in [queues['oferta'], *queues['leituras']]:
            row.update(sid_rx=57, sid_tx=88)
        result = self.check(include_traffic=True)
        self.assertEqual(result['rota_observada'], 3)
        self.assertIn('outra rota', result['divergencias'][0])
        self.assertNotIn('trafego', result)

    def test_explicit_and_implicit_alloc_id(self):
        self.profile['atribuicoes'].update(onu_id=42, alloc_id=1451, gem='dinamico')
        self.assertFalse(self.issues())
        self.profile['atribuicoes']['alloc_id'] = 'onu_id'
        self.assertIn('Slot', self.issues())
        self.prep['scheduler']['slot_omcc'] = self.capture['queues']['slot_omcc'] = 17
        self.capture['olt']['alloc_id'] = self.capture['queues']['oferta']['alloc_id'] = 42
        self.capture['onu'] = self.capture['onu'].replace(b'alloc_id=1451', b'alloc_id=42')
        self.assertFalse(self.issues())
        self.profile['atribuicoes']['alloc_id'] = 'dinamico'
        self.assertTrue(plan.compare_assignment(self.profile, plan.offline.normalize(self.capture['olt'])))

    def test_matching_readbacks_can_disagree_with_plan(self):
        onu = self.capture['onu']
        self.capture['olt']['criptografado'] = True
        self.assertIn('fora do perfil', self.issues(onu=onu.replace(b'criptografado=0', b'criptografado=1')))
        self.assertIn('sem confirmação', self.issues(onu=onu.replace(b'criptografado=0', b'criptografado=?')))

    def test_wrong_generation_or_retired_wan(self):
        wan = self.capture['wan']
        for bad in (wan.replace(b'generation=9', b'generation=8'),
                    wan.replace(b'up=1 carrier=1 ipv4=1 stale=0', b'up=0 carrier=0 ipv4=1 stale=1'),
                    wan.replace(b'v2', b'v1').replace(b' stale=0', b'')):
            self.assertTrue(self.issues(include_traffic=True, wan=bad))
        self.assertFalse(self.check(wan=None)['wan_fornecida'])

    def test_traffic_matches_grant_and_thresholds(self):
        row = self.check(include_traffic=True)
        self.assertFalse(row['divergencias'])
        self.assertEqual((row['geracao'], row['trafego']['rodada'], row['trafego']['consultas_dns']), (9, 2, 4))
        self.profile['metas'].update(mtu_ip=1492, rtt_p95_max_us=98, subida_min_kbit_s=100000)
        self.assertEqual(len(self.check(include_traffic=True)['divergencias']), 3)

    def test_exact_thresholds_without_rounding(self):
        targets = dict(self.profile['metas'], perda_max_ppm=1000, rtt_p95_max_us=100)
        row = dict(mtu_ipv4=1500, ipv4_df_recusado=1501, udp=dict(p95_ns=100000, perdidos=1, enviados=1000),
                   tcp=dict(bytes_por_sentido=125000, subida_ns=1000000000, descida_ns=1000000000))
        self.assertEqual(plan.check_targets(targets, row), [])
        row['udp'].update(p95_ns=100001, enviados=999)
        row['tcp'].update(subida_ns=1000000001, descida_ns=1000000001)
        self.assertEqual(len(plan.check_targets(targets, row)), 4)

    def test_unmatched_or_broken_traffic(self):
        for changes in (dict(traffic=b'{}'), dict(series=b'invalido'), dict(series=self.run_data['series']+b' '),
                        dict(wan=self.capture['wan'].replace(b'ifindex=6', b'ifindex=7'))):
            args = {**self.run_data, **changes}
            with self.assertRaises(ValueError):
                self.check(**args)
        self.profile['acesso']['metodo'] = 'pppoe'
        with self.assertRaises(ValueError):
            self.check(include_traffic=True)

    def test_all_paths_must_fit_queue_window(self):
        rows = self.capture['queues']['leituras']
        for index, boundary in [(3, 82587095411), (5, 166978859339)]:
            old = rows[index]['ns']
            rows[index]['ns'] = boundary
            with self.assertRaisesRegex(ValueError, 'Filas'):
                self.check(include_traffic=True)
            rows[index]['ns'] = old

    def test_console_reconstructs_exact_exports(self):
        import test_vm
        trials = []
        plan.offline.qemu_series(self.run_data['series'], CRC, captures=trials)
        raw = trials, self.run_data['traffic'], json.dumps(self.capture['queues']).encode()
        with patch.object(test_vm, 'replay_guest', return_value=raw) as replay:
            result = plan.from_guest(TABLE, HERE/'vm/../exemplo-filas.json')
            replay.assert_called_once_with(TABLE, HERE/'exemplo-filas.json')
        self.assertEqual(result['series'], self.run_data['series'])
        self.assertFalse(plan.check(self.profile, CRC, **self.prep, olt=self.capture['olt'], **result)['divergencias'])
        with patch.object(test_vm, 'replay_guest', side_effect=RuntimeError('privado')):
            with self.assertRaisesRegex(ValueError, '^Cabeçalho .* inconsistente$'):
                plan.from_guest(TABLE, TABLE)

    def test_cli_exit_codes_and_privacy(self):
        def run(path, expected, *args):
            out, err = StringIO(), StringIO()
            with patch.object(sys, 'argv', ['olt_profile', '--perfil', str(path), *args]), \
                    patch.object(plan.offline, 'report', return_value={'crc32': CRC}), \
                    redirect_stdout(out), redirect_stderr(err):
                try:
                    code = plan.main()
                except SystemExit as exc:
                    code = exc.code
            self.assertEqual(code, expected)
            self.assertNotIn('privado', out.getvalue()+err.getvalue())
            if code == 2:
                self.assertFalse(out.getvalue())
            else:
                self.assertFalse(json.loads(out.getvalue())['console_conferido'])
        run(EXAMPLE, 0)
        service = ('--serie-servico', str(HERE/'exemplo-serie-servico.json'))
        run(EXAMPLE, 0, *service, '--agendador', str(TABLE))
        run(EXAMPLE, 2, *service)
        run(EXAMPLE, 2, '--perfil-apos', str(EXAMPLE))
        run(EXAMPLE, 2, *service, '--agendador', str(TABLE), '--wan', str(HERE/'exemplo-wan.txt'))
        run(HERE/'perfil-olt.json', 1)
        run(EXAMPLE, 2, '--captura-qemu', 'a', 'b', '--wan', str(HERE/'exemplo-wan.txt'))
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/'teste'
            for data in (b'{"privado":1,"privado":2}', b'{"privado":1}', b'null', b'[', b'\xff'):
                path.write_bytes(data)
                run(path, 2)
                self.assertEqual(path.read_bytes(), data)


if __name__ == '__main__':
    unittest.main()
