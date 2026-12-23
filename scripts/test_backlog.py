"""Offline tests for the bench evidence. Does not require a firmware build."""
from contextlib import redirect_stdout
import csv
from hashlib import sha256
from io import BytesIO, StringIO
from pathlib import Path
import re
from tempfile import TemporaryDirectory
import unittest
from zipfile import ZipFile, ZIP_DEFLATED

from check_backlog import (ROOT, ATTEMPT_FIELDS, check_attempts, check_links, read_rows, report_attempts,
                           validate, verify_gmac_record, verify_history, verify_kernel_notes, write_attempts,
                           verify_kit, verify_protection_table, verify_qemu_tables, verify_queue_window, verify_table,
                           show_item, verify_inconclusive, verify_scheduler_record, verify_omci_record,
                           verify_descriptor_record, verify_signal_record, verify_wiring_template, verify_wifi_record,
                           pending_table, verify_pending, verify_olt_record, verify_olt_template, verify_gem_record,
                           verify_tcp_record, verify_management_record)


class Evidence(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with (ROOT/'BACKLOG.csv').open(encoding='utf-8', newline='') as src:
            cls.rows = read_rows(src)
        cls.roadmap = (ROOT/'ROADMAP.md').read_text(encoding='utf-8').splitlines()
        cls.md = (ROOT/'BACKLOG.md').read_text(encoding='utf-8')

    def test_archived_reports(self):
        history = ROOT/'openwrt/history'
        index = (history/'README.md').read_text(encoding='utf-8')
        reports = {p.name for p in history.glob('RELATORIO-*.md')}
        self.assertTrue(reports)
        rows = re.findall(r'^\| \[([0-9a-f]{8})\]\(([^)]+)\)', index, re.M)
        self.assertCountEqual([name for _, name in rows], reports)
        for crc, name in rows:
            self.assertEqual(name, f'RELATORIO-{crc}.md')
        for page in history.glob('*.md'):
            body = page.read_text(encoding='utf-8')
            for link in re.findall(r'\]\(([^)#]+)', body):
                if link.startswith(('https://', 'http://')):
                    continue
                with self.subTest(page=page.name, link=link):
                    path = (history/link).resolve()
                    self.assertTrue(path.is_relative_to(ROOT) and path.is_file())
                    self.assertNotIn(path, (history.parent/'UF-WIFI-RAM.uImage', history.parent/'UF-WIFI.dtb'))
        for log in history.glob('TENTATIVAS-*.csv'):
            crc = log.stem.split('-')[1]
            self.assertIn(f'RELATORIO-{crc}.md', reports)
            with log.open(encoding='utf-8', newline='') as src:
                check_attempts(self.rows, src, image=crc)

    def test_wifi_record(self):
        base = ROOT/'openwrt'
        crc = '21d1b9a1'
        report = (base/f'RELATORIO-{crc}.md').read_text().splitlines()
        raw = (base/'gpon/exemplo-wifi.json').read_bytes()
        verify_wifi_record(report, raw, crc)
        for before, after in [(b'simulacao', b'bancada'), (b'5000', b'6000'),
                              (b'"recebidos": 64', b'"recebidos": 63'),
                              (b'"retorno_ms": 12000', b'"retorno_ms": 12001')]:
            with self.subTest(before=before), self.assertRaises(ValueError):
                verify_wifi_record(report, raw.replace(before, after, 1), crc)
        start = next(i for i, row in enumerate(report) if row.startswith('| Wi-Fi fictício |'))
        for i in range(start, start+8):
            with self.subTest(i=i), self.assertRaises(ValueError):
                verify_wifi_record(report[:i]+report[i+1:], raw, crc)

    def test_blank_wiring_template(self):
        base = ROOT/'openwrt'
        crc = '21d1b9a1'
        report = (base/f'RELATORIO-{crc}.md').read_text(encoding='utf-8').splitlines()
        tree = (base/'UF-WIFI.dtb').read_bytes()
        template = (base/'gpon/mapa-transceptor.json').read_bytes()
        verify_wiring_template(report, crc, template, tree)
        with self.assertRaises(ValueError):
            verify_wiring_template(report, crc, template.replace(b'null', b'"inventado"', 1), tree)
        start = next(i for i, row in enumerate(report) if row.startswith('| Pino reservado |'))
        for i in range(start, start+9):
            with self.assertRaises(ValueError):
                verify_wiring_template(report[:i]+report[i+1:], crc, template, tree)

    def test_blank_olt_template(self):
        raw = (ROOT/'openwrt/gpon/perfil-olt.json').read_bytes()
        self.assertEqual(verify_olt_template(raw, '21d1b9a1'), 37)
        for old, new in [(b'null', b'"bancada"'), (b'"metodo": null', b'"metodo": "somente_sn"'),
                         (b'"gem": null', b'"gem": null, "gem": null')]:
            with self.assertRaises(ValueError):
                verify_olt_template(raw.replace(old, new, 1), '21d1b9a1')

    def test_olt_plan_and_observations(self):
        base = ROOT/'openwrt'
        crc = '21d1b9a1'
        report = (base/f'RELATORIO-{crc}.md').read_text(encoding='utf-8').splitlines()
        docs = [(base/'gpon'/file).read_bytes() for file in
                ('perfil-olt.json', 'exemplo-perfil-olt.json', 'vm/queue-profile.json')]
        files = {}
        for name in ('perfil-omci.json', 'olt.json', 'onu.txt', 'filas.json', 'wan.txt', 'trafego.json'):
            path = 'openwrt/gpon/exemplo-' + name
            files[path] = (ROOT/path).read_bytes()
        series = (base/f'QEMU-{crc}.zip').read_bytes()
        verify_olt_record(report, crc, *docs, files, series)
        start = next(i for i, row in enumerate(report) if row.startswith('| Perfil simulado da OLT |'))
        for i in range(start, start+18):
            with self.assertRaises(ValueError):
                verify_olt_record(report[:i]+report[i+1:], crc, *docs, files, series)
        for old, new in [(b'1724', b'1725'), (b'sn_com_senha', b'somente_sn'), (b'1500', b'1492')]:
            with self.assertRaises(ValueError):
                verify_olt_record(report, crc, docs[0], docs[1].replace(old, new), docs[2], files, series)

    def test_guest_gem(self):
        base, crc = ROOT/'openwrt', '21d1b9a1'
        report = (base/f'RELATORIO-{crc}.md').read_text(encoding='utf-8').splitlines()
        files = ['gpon/exemplo-perfil-olt.json', 'gpon/vm/queue-profile.json',
                 f'GEM-{crc}.json', f'GEM-TRAFEGO-{crc}.json', f'GEM-RETOMADAS-{crc}.zip',
                 'gpon/exemplo-serie-servico.json']
        raw = [(base/path).read_bytes() for path in files]
        verify_gem_record(report, crc, *raw)
        start = next(i for i, line in enumerate(report) if line.startswith('| Retomada do GEM |'))
        for i in range(start, start+5):
            with self.assertRaises(ValueError):
                verify_gem_record(report[:i]+report[i+1:], crc, *raw)
        for i, old, new in ((2, b'encrypted=0', b'encrypted=1'), (2, b'sid_rx=53', b'sid_rx=52'),
                            (5, b'epoch=3', b'epoch=2'), (5, b'"erro_ns": 250', b'"erro_ns": 2000')):
            changed = raw.copy()
            changed[i] = changed[i].replace(old, new, 1)
            with self.assertRaises(ValueError):
                verify_gem_record(report, crc, *changed)
        for i, alt in ((3, f'SINAL-TRAFEGO-{crc}.json'), (4, f'SINAL-RETOMADAS-{crc}.zip')):
            mixed = raw.copy()
            mixed[i] = (base/alt).read_bytes()
            with self.assertRaises(ValueError):
                verify_gem_record(report, crc, *mixed)

    def test_guest_management(self):
        base, crc = ROOT/'openwrt', '21d1b9a1'
        report = (base/f'RELATORIO-{crc}.md').read_text(encoding='utf-8').splitlines()
        files = [f'{name}-{crc}.{ext}' for name, ext in
                 (('PONTAS', 'txt'), ('TRAFEGO', 'json'), ('RETOMADAS', 'zip'))]
        raw = [(base/('HTTPS-'+name)).read_bytes() for name in files]
        verify_management_record(report, crc, *raw)
        start = next(i for i, line in enumerate(report) if line.startswith('| Falha do serviço |'))
        for i in range(start, start+6):
            with self.assertRaises(ValueError):
                verify_management_record(report[:i]+report[i+1:], crc, *raw)
        older = [(base/('TCP-'+name)).read_bytes() for name in files]
        with self.assertRaises(ValueError):
            verify_management_record(report, crc, *older)
        for i, alternate in enumerate(older):
            with self.assertRaises(ValueError):
                verify_management_record(report, crc, *raw[:i], alternate, *raw[i+1:])
        for field in (b'tls=verified', b'index=matched', b'name=uf-wifi-ram', b'allowed=24'):
            with self.assertRaises(ValueError):
                verify_management_record(report, crc, raw[0].replace(field, b'unknown', 1), *raw[1:])

    def test_guest_tcp(self):
        base, crc = ROOT/'openwrt', '21d1b9a1'
        report = (base/f'RELATORIO-{crc}.md').read_text(encoding='utf-8').splitlines()
        raw = [(base/f'TCP-{label}-{crc}.{ext}').read_bytes() for label, ext in
               (('PONTAS', 'txt'), ('TRAFEGO', 'json'), ('RETOMADAS', 'zip'), ('MEDICOES', 'csv'))]
        verify_tcp_record(report, crc, *raw)
        start = next(i for i, line in enumerate(report) if line.startswith('| Modalidade TCP |'))
        for i in range(start, start+6):
            with self.assertRaises(ValueError):
                verify_tcp_record(report[:i]+report[i+1:], crc, *raw)
        for i, bad in enumerate((raw[0].replace(b'endpoints=v5', b'endpoints=v4'),
                                 (base/f'GEM-TRAFEGO-{crc}.json').read_bytes(),
                                 (base/f'GEM-RETOMADAS-{crc}.zip').read_bytes(),
                                 raw[3].replace(b'subida', b'descida', 1))):
            with self.assertRaises(ValueError):
                verify_tcp_record(report, crc, *raw[:i], bad, *raw[i+1:])
        for i, row in enumerate(raw[-1].splitlines(keepends=True)):
            with self.subTest(row=i), self.assertRaises(ValueError):
                verify_tcp_record(report, crc, *raw[:-1], raw[-1].replace(row, b'', 1))

    def test_guest_signal(self):
        base = ROOT/'openwrt'
        crc = '21d1b9a1'
        report = (base/f'RELATORIO-{crc}.md').read_text(encoding='utf-8').splitlines()
        files = [f'SINAL-{crc}.json', f'SINAL-TRAFEGO-{crc}.json', f'SINAL-RETOMADAS-{crc}.zip',
                 'gpon/exemplo-serie-onu.json', 'gpon/exemplo-serie-medidor.json',
                 'gpon/instrumento.json', 'gpon/exemplo-instrumento.json']
        raw = [(base/path).read_bytes() for path in files]
        verify_signal_record(report, crc, *raw)
        for header, length in [('| Intervalo do QEMU |', 9), ('| Par simulado |', 6), ('| Medidor fictício |', 4)]:
            start = next(i for i, row in enumerate(report) if row.startswith(header))
            for i in range(start, start+length):
                changed = report.copy()
                changed[i] = report[i][:-1] + '0 |'
                with self.assertRaises(ValueError):
                    verify_signal_record(changed, crc, *raw)
        for i, path in [(1, 'gpon/exemplo-trafego.json'), (2, f'QEMU-{crc}.zip'),
                        (5, 'gpon/exemplo-instrumento.json'), (6, 'gpon/instrumento.json')]:
            mixed = raw.copy()
            mixed[i] = (base/path).read_bytes()
            with self.assertRaises(ValueError):
                verify_signal_record(report, crc, *mixed)

    def test_guest_descriptors(self):
        raw = (ROOT/'openwrt/DESCRITORES-21d1b9a1.json').read_bytes()
        report = (ROOT/'openwrt/RELATORIO-21d1b9a1.md').read_text(encoding='utf-8').splitlines()
        start = next(i for i, line in enumerate(report) if line.startswith('| Anel OMCI |'))
        table = report[start:start+6]
        verify_descriptor_record(table, raw, '21d1b9a1', 180)
        for i, line in enumerate(table):
            changed = table.copy()
            changed[i] = line[:-1] + '0 |'
            with self.assertRaises(ValueError):
                verify_descriptor_record(changed, raw, '21d1b9a1', 180)
        for key, other in ((b'9ca00000', b'9ca00001'), (b'00b00040', b'00b00041'),
                           (b'basico', b'estendido'), (b'simulacao', b'bancada'),
                           (b'80000800', b'c0000800'), (b'21d1b9a1', b'00000000')):
            with self.assertRaises(ValueError):
                verify_descriptor_record(table, raw.replace(key, other, 1), '21d1b9a1', 180)
        with self.assertRaises(ValueError):
            verify_descriptor_record(table, raw, '21d1b9a1', 179)

    def test_omci_history(self):
        raw = (ROOT/'openwrt/OMCI-21d1b9a1.csv').read_bytes()
        report = (ROOT/'openwrt/RELATORIO-21d1b9a1.md').read_text(encoding='utf-8').splitlines()
        start = next(i for i, line in enumerate(report) if line.startswith('| Pedidos OMCI |'))
        table = report[start:start+9]
        verify_omci_record(table, raw, '21d1b9a1')
        for i, line in enumerate(table):
            changed = table.copy()
            changed[i] = line[:-1] + '0 |'
            with self.assertRaises(ValueError):
                verify_omci_record(changed, raw, '21d1b9a1')
        for bad in (raw.replace(b'"mib_reset"', b'"delete"'), raw.replace(b'"123"', b'"124"'),
                    raw.replace(b'"QEMU"', b'"placa"'), raw.replace(b'"140"', b'"141"')):
            with self.assertRaises(ValueError):
                verify_omci_record(table, bad, '21d1b9a1')

    def test_backlog_and_stale_references(self):
        rows, roadmap, md = self.rows, self.roadmap, self.md
        self.assertEqual(validate(rows, roadmap, md), sum(bool(r['Resultado']) for r in rows))
        for field, value in (('Resultado', 'Dado divergente'), ('Origem', 'ROADMAP.md#L1'),
                             ('Evidência atual', 'Ausente'), ('Fontes locais', 'missing.py'),
                             ('Referência da evidência', rows[0]['Referência da evidência'] + '-erro'),
                             ('Data da última tentativa', '2026-02-30')):
            with self.subTest(field=field), self.assertRaises(ValueError):
                validate([{**rows[0], field: value}, *rows[1:]], roadmap, md)
        with self.assertRaises(ValueError):
            validate(rows, roadmap + ['- [ ] Pendência sem ficha'], md)

    def test_inconclusive_items_and_direct_dependencies(self):
        rows = self.rows
        name = rows[0]['Referência da evidência'].split('#')[0]
        history = ROOT / name.replace('RELATORIO-', 'TENTATIVAS-').replace('.md', '.csv')
        with history.open(encoding='utf-8', newline='') as f:
            unresolved = {row['ID'] for row in csv.DictReader(f) if row['Resultado'] == 'inconclusivo'}
        overview = self.md.split('## Índice das pendências')[0]
        indexed = [line.split(' | ') for line in overview.splitlines() if line.startswith('| [GPON-')]
        self.assertEqual(len(indexed), len(unresolved))
        for key, fields in zip(sorted(unresolved), indexed, strict=True):
            self.assertEqual(fields[0], f'| [{key}](#{key.lower()})')
            self.assertTrue(fields[1].strip())
            uses = [r['ID'] for r in rows if key in r['IDs que fornecem insumos'].split(' | ')]
            self.assertEqual(fields[2], ', '.join(f'[{k}](#{k.lower()})' for k in uses) + ' |')

        with history.open(encoding='utf-8', newline='') as f:
            groups = {}
            check_attempts(rows, f, groups=groups)
        verify_inconclusive(self.md, rows, groups)
        original = ' | '.join(indexed[0])
        for bad in ('', original + '\n' + original, original.replace(indexed[0][1], ''),
                    original.replace('[GPON-09](#gpon-09)', '[GPON-11](#gpon-11)')):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                verify_inconclusive(self.md.replace(original, bad), rows, groups)

    def test_pending_order_and_open_inputs(self):
        table = pending_table(self.rows)
        self.assertEqual(table, pending_table(list(reversed(self.rows))))
        verify_pending(self.md, self.rows)
        lines = table.splitlines()[2:]
        self.assertEqual(len(lines), 29)
        levels = {}
        for line in lines:
            level, link, priority, title, sources = line[2:-2].split(' | ')
            key = link[1:8]
            row = next(r for r in self.rows if r['ID'] == key)
            deps = [p for p in row['IDs que fornecem insumos'].split(' | ') if p]
            self.assertEqual(int(level), 1 + max((levels[k] for k in deps), default=0))
            self.assertNotIn(key, levels)
            self.assertEqual(title, row['Título'])
            self.assertTrue(priority.startswith(row['Prioridade sugerida']))
            self.assertEqual('condicional' in priority, key in ('GPON-22', 'GPON-28'))
            self.assertEqual(sources, ', '.join(f'[{k[-2:]}](#{k.lower()})' for k in deps) or '—')
            levels[key] = int(level)
        self.assertEqual([k for k in levels if levels[k] == 1], ['GPON-01', 'GPON-08', 'GPON-19'])
        self.assertEqual(levels['GPON-29'], 16)

    def test_pending_recomputes_when_an_input_closes(self):
        rows = [{**r, 'Situação': 'Concluído'} if r['ID'] == 'GPON-08' else r for r in self.rows]
        table = pending_table(rows)
        self.assertNotIn('#gpon-08', table)
        self.assertIn('| 1 | [GPON-09](#gpon-09)', table)
        self.assertIn('| 2 | [GPON-10](#gpon-10)', table)
        self.assertEqual(len(table.splitlines()), 30)
        with self.assertRaises(ValueError):
            verify_pending(self.md, rows)

    def test_pending_rejects_omissions_duplicates_and_reordering(self):
        table = pending_table(self.rows)
        lines = table.splitlines()
        for i in range(2, len(lines)):
            altered = lines[i].replace(' | P', ' | X', 1)
            for replacement in ([], [lines[i]]*2, [altered]):
                bad = '\n'.join(lines[:i] + replacement + lines[i+1:])
                with self.subTest(index=i), self.assertRaises(ValueError):
                    verify_pending(self.md.replace(table, bad), self.rows)
        for bad in (table.replace('[08](#gpon-08)', '[12](#gpon-12)', 1),
                    '\n'.join(lines[:2] + lines[:1:-1]), table + '\n' + table):
            with self.assertRaises(ValueError):
                verify_pending(self.md.replace(table, bad), self.rows)

    def test_item_includes_only_public_fields_and_distinct_dependencies(self):
        for row in self.rows:
            buf = StringIO()
            with redirect_stdout(buf):
                show_item(self.rows, row['ID'])
            result = buf.getvalue()
            self.assertIn(row['Título'], result)
            for field in ('Trabalho pendente', 'Preparo sem serial', 'Critério de aceite', 'Evidência a guardar'):
                self.assertIn(row[field], result)
            affected = [s for s in result.splitlines() if s.startswith('Uso ')]
            self.assertEqual(len(affected), 2)
            for other in self.rows:
                direct = row['ID'] in other['IDs que fornecem insumos'].split(' | ')
                self.assertEqual(other['ID'] in affected[0], direct)
                if direct or other == row:
                    self.assertNotIn(other['ID'], affected[1])
        buf = StringIO()
        with redirect_stdout(buf):
            show_item(self.rows, 'GPON-17')
        self.assertIn('Uso indireto · GPON-21, GPON-22, GPON-24, GPON-25, GPON-26, GPON-27, GPON-29\n',
                      buf.getvalue())
        for key in ('', 'GPON-00', 'GPON-30', '17'):
            buf = StringIO()
            with redirect_stdout(buf), self.assertRaises(ValueError):
                show_item(self.rows, key)
            self.assertEqual(buf.getvalue(), '')

    def test_scheduler_record(self):
        data = (b'queues=v1 source=qemu crc32=1234abcd\n'
                b'scheduler=v1 generation=7 installed=5 restored=4\n'
                b'scheduler=v1 generation=11 installed=8 restored=8\n'
                b'scheduler=v1 generation=12 installed=9 restored=9\n'
                b'scheduler=v1 generation=254 installed=97 restored=250\n'
                b'qmap=v1 refused=18 aborted=4 writes=1218 opened=101 closed=101 restored=254\n')
        table = """| Geração ativa | Instalações acumuladas | Reservas devolvidas |
| ---: | ---: | ---: |
| 7 | 5 | 4 |
| 11 | 8 | 8 |
| 12 | 9 | 9 |
| 254 | 97 | 250 |

| Escritas nos seletores e na admissão | Aberturas TX | Fechamentos TX | Devoluções |
| ---: | ---: | ---: | ---: |
| 1218 | 101 | 101 | 254 |""".splitlines()
        verify_scheduler_record(table, data, '1234abcd')
        for bad in (data[:-1], data + b'\n', data.replace(b'qemu', b'placa'), data.replace(b'101', b'100'),
                    data.replace(b'1234abcd', b'1234abce'), data.replace(b'\n', b'\r\n')):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                verify_scheduler_record(table, bad, '1234abcd')
        for i in range(len(table)):
            if table[i]:
                with self.subTest(i=i), self.assertRaises(ValueError):
                    verify_scheduler_record(table[:i] + table[i+1:], data, '1234abcd')

    def test_scheduler_management_gate(self):
        crc = '21d1b9a1'
        base = ROOT/'openwrt'
        data = (base/f'AGENDADOR-OMCC-{crc}.txt').read_bytes()
        report = (base/f'RELATORIO-{crc}.md').read_text().splitlines()
        verify_scheduler_record(report, data, crc, sid_gate=True)
        old = (base/f'AGENDADOR-{crc}.txt').read_bytes()
        for bad in (old, data.replace(b'queues=v2', b'queues=v1'), data.replace(b'sidgate=v2', b'sidgate=v1'),
                    data.replace(b'shared=188', b'shared=189'), data.replace(b'inactive=15', b'inactive=14'),
                    data.replace(b'opens=29', b'opens=30'), data.replace(b'dropped=1', b'dropped=0'),
                    data[:data.index(b'omcctx=')], data + data.splitlines(keepends=True)[-1]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                verify_scheduler_record(report, bad, crc, sid_gate=True)
        start = report.index('| Controle do SID de gerenciamento | Total |')
        for i in range(start, start + 15):
            with self.subTest(i=i), self.assertRaises(ValueError):
                verify_scheduler_record(report[:i] + report[i+1:], data, crc, sid_gate=True)

    def test_scheduler_data_feedback(self):
        crc = '21d1b9a1'
        base = ROOT/'openwrt'
        raw = (base/f'AGENDADOR-DADOS-{crc}.txt').read_bytes()
        report = (base/f'RELATORIO-{crc}.md').read_text().splitlines()
        verify_scheduler_record(report, raw, crc, data=True)
        old = (base/f'AGENDADOR-OMCC-{crc}.txt').read_bytes()
        for bad in (old, raw.replace(b'queues=v3', b'queues=v2'), raw.replace(b'gem=48', b'gem=16'),
                    raw.replace(b'cycles=3', b'cycles=2'), raw.replace(b'profiles=8', b'profiles=08'),
                    raw.replace(b'drops=4', b'drops=3'), raw.replace(b'opens=29', b'opens=30'),
                    raw.replace(b'idle=3', b'idle=4'), raw.replace(b'lost=36', b'lost=35'),
                    raw[:raw.index(b'datafeedback=')], raw + raw.splitlines(keepends=True)[-1]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                verify_scheduler_record(report, bad, crc, data=True)
        start = report.index('| Retorno do motor de dados | Total |')
        for i in range(start, report.index('', start)):
            with self.subTest(i=i), self.assertRaises(ValueError):
                verify_scheduler_record(report[:i] + report[i+1:], raw, crc, data=True)

    def test_scheduler_drain(self):
        crc = '21d1b9a1'
        base = ROOT/'openwrt'
        raw = (base/f'AGENDADOR-PARADA-{crc}.txt').read_bytes()
        report = (base/f'RELATORIO-{crc}.md').read_text().splitlines()
        verify_scheduler_record(report, raw, crc, drain=True)
        old = (base/f'AGENDADOR-DADOS-{crc}.txt').read_bytes()
        marker = raw.splitlines(keepends=True)[-1]
        corrupt = [raw[:-len(marker)] + marker.replace(field, field+b'0') for field in marker.split()[1:]]
        for bad in (old, raw.replace(b'queues=v4', b'queues=v3'), raw.replace(b'gem=48', b'gem=16'),
                    raw.replace(b'claims=4', b'claims=3'), raw.replace(b'writes=1218', b'writes=1219'),
                    raw[:-len(marker)], raw+marker, *corrupt):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                verify_scheduler_record(report, bad, crc, drain=True)
        start = report.index('| Parada das filas de dados | Total |')
        for i in range(start, report.index('', start)):
            with self.subTest(i=i), self.assertRaises(ValueError):
                verify_scheduler_record(report[:i] + report[i+1:], raw, crc, drain=True)

    def test_gmac_feedback_record(self):
        crc = '21d1b9a1'
        base = ROOT/'openwrt'
        data = (base/f'GMAC-RETORNO-{crc}.txt').read_bytes()
        old = (base/f'GMAC-IRQ-{crc}.txt').read_bytes()
        report = (base/f'RELATORIO-{crc}.md').read_text().splitlines()
        verify_gmac_record(report, data, crc, feedback=True)
        for raw in (old, data.replace(b'gmac=v6', b'gmac=v5'), data.replace(b'refused=8', b'refused=7'),
                    data.replace(b'retained=20', b'retained=19'), data.replace(b'busy=', b'busy=1'),
                    data.replace(b'rxfeedback=', b'bad='), data + data.splitlines(keepends=True)[1]):
            with self.subTest(raw=raw), self.assertRaises(ValueError):
                verify_gmac_record(report, raw, crc, feedback=True)
        start = report.index('| GMAC com leitura independente do RX2 | Total |')
        for i in range(start, report.index('', start)):
            with self.subTest(i=i), self.assertRaises(ValueError):
                verify_gmac_record(report[:i] + report[i+1:], data, crc, feedback=True)

    def test_gmac_tx_record(self):
        crc = '21d1b9a1'
        base = ROOT/'openwrt'
        data = (base/f'GMAC-TX-{crc}.txt').read_bytes()
        old = (base/f'GMAC-RETORNO-{crc}.txt').read_bytes()
        report = (base/f'RELATORIO-{crc}.md').read_text().splitlines()
        verify_gmac_record(report, data, crc, tx=True)
        rows = data.splitlines(keepends=True)
        for raw in (old, data.replace(b'gmac=v7', b'gmac=v6'), data.replace(b'aliases=2', b'aliases=1'),
                    data.replace(b'opens=29', b'opens=28'), data.replace(b'active=', b'active=1'),
                    data.replace(b'samples=', b'samples=1', 1), data.replace(rows[1], b''),
                    data.replace(rows[2], b''), data + rows[1]):
            with self.subTest(raw=raw), self.assertRaises(ValueError):
                verify_gmac_record(report, raw, crc, tx=True)
        start = report.index('| GMAC com retorno de TX por SID | Total |')
        for i in range(start, report.index('', start)):
            with self.subTest(i=i), self.assertRaises(ValueError):
                verify_gmac_record(report[:i] + report[i+1:], data, crc, tx=True)

    def test_gmac_stop_record(self):
        crc = '21d1b9a1'
        base = ROOT/'openwrt'
        data = (base/f'GMAC-PARADA-{crc}.txt').read_bytes()
        old = (base/f'GMAC-TX-{crc}.txt').read_bytes()
        report = (base/f'RELATORIO-{crc}.md').read_text().splitlines()
        verify_gmac_record(report, data, crc, stop=True)
        marker = data.splitlines(keepends=True)[-1]
        head = data[:-len(marker)]
        corrupt = [head + marker.replace(k, k+b'0') for k in marker.split()[1:]]
        for raw in (old, data.replace(b'gmac=v8', b'gmac=v7'), data.replace(b'requests=2', b'requests=3'),
                    data.replace(b'first=1', b'first=3'), data.replace(b'next=3', b'next=5'),
                    data.replace(b'samples=', b'samples=1', 1), head, marker + head, data + marker, *corrupt):
            with self.subTest(raw=raw), self.assertRaises(ValueError):
                verify_gmac_record(report, raw, crc, stop=True)
        start = report.index('| GMAC com liberação do RX2 antes da remoção da IRQ | Total |')
        for i in range(start, report.index('', start)):
            with self.subTest(i=i), self.assertRaises(ValueError):
                verify_gmac_record(report[:i] + report[i+1:], data, crc, stop=True)

    def test_gmac_record(self):
        evidence = (b'gmac=v1 source=qemu crc32=1234abcd\n'
                    b'rxirq=v1 refused=2 enabled=73 disabled=73 samples=821 ack=50 shared=9 lan=37\n'
                    b'rxfence=v1 retained=6 confirmed=562\n'
                    b'rxring=v2 probes=26 retained=26 cursor=2 writes=204 bases=159 samples=3775\n')
        table = """| Contador do GMAC virtual | Total |
| --- | ---: |
| Habilitações de IRQ | 73 |
| Bloqueios de IRQ | 73 |
| Leituras de ISR1 | 821 |
| Confirmações seletivas | 50 |
| Confirmações com LAN pendente | 9 |
| Eventos atendidos pela LAN | 37 |
| Paradas confirmadas | 562 |
| Escritas no segundo anel | 204 |
| Escritas da base | 159 |
| Leituras completas da configuração | 3775 |""".splitlines()
        verify_gmac_record(table, evidence, '1234abcd')
        gate = evidence.replace(b'gmac=v1', b'gmac=v2').replace(
            b'rxirq=', b'rxgate=v1 refused=5 stopped=6 opens=12 injected=9 closes=21\nrxirq=')
        combined = (['| Contador com admissão do segundo anel | Total |'] + table[1:] +
                    ['| Aberturas pelo adaptador | 12 |', '| Fluxos já abertos no teste | 9 |',
                     '| Fechamentos pelo adaptador | 21 |'])
        verify_gmac_record(combined, gate, '1234abcd', gate=True)
        owner = gate.replace(b'gmac=v2', b'gmac=v3').replace(
            b'rxgate=', b'rxowner=v1 refused=20 retained=14 preopen=5 conflicts=2 rebound=1\nrxgate=')
        bound = (['| Contador com vínculo do GMAC | Total |'] + combined[1:] +
                 ['| Vínculos recusados | 20 |', '| Retenções por divergência do vínculo | 14 |',
                  '| Aberturas recusadas antes do comando | 5 |', '| Conflitos entre controladores | 2 |',
                  '| Novos vínculos após liberação | 1 |'])
        verify_gmac_record(bound, owner, '1234abcd', owner=True)
        for field in (b'refused=20', b'retained=14', b'preopen=5', b'conflicts=2', b'rebound=1'):
            with self.subTest(field=field), self.assertRaises(ValueError):
                verify_gmac_record(bound, owner.replace(field, field + b'0'), '1234abcd', owner=True)
        for i in range(len(combined), len(bound)):
            with self.subTest(row=i), self.assertRaises(ValueError):
                verify_gmac_record(bound[:i] + bound[i+1:], owner, '1234abcd', owner=True)
        with self.assertRaises(ValueError):
            verify_gmac_record(bound, gate, '1234abcd', owner=True)
        for bad in (evidence, gate.replace(b'closes=21', b'closes=20'),
                    gate.replace(b'stopped=6', b'stopped=5'), gate.replace(b'gmac=v2', b'gmac=v1')):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                verify_gmac_record(combined, bad, '1234abcd', gate=True)
        with self.assertRaises(ValueError):
            verify_gmac_record(combined[:-1], gate, '1234abcd', gate=True)
        with self.assertRaises(ValueError):
            verify_gmac_record(table, gate, '1234abcd')
        for bad in (evidence + b'extra\n', evidence.replace(b'1234abcd', b'1234abce'),
                    evidence.replace(b'qemu', b'board'), evidence.replace(b'cursor=2', b'cursor=1'),
                    evidence.replace(b'562', b'186'), evidence.replace(b'3775', b'3776')):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                verify_gmac_record(table, bad, '1234abcd')
        for i in range(2, len(table)):
            with self.subTest(row=i), self.assertRaises(ValueError):
                verify_gmac_record(table[:i] + table[i+1:], evidence, '1234abcd')

    def test_gmac_integration(self):
        crc = '21d1b9a1'
        base = ROOT/'openwrt'
        raw = (base/f'GMAC-OMCC-{crc}.txt').read_bytes()
        lines = (base/f'RELATORIO-{crc}.md').read_text(encoding='utf-8').splitlines()
        verify_gmac_record(lines, raw, crc, integrated=True)
        rows = raw.splitlines(keepends=True)
        self.assertEqual(len(rows), 9)
        cases = [raw[:-1], raw.replace(b'\n', b'\r\n'), raw.replace(b'v4', b'v3'),
                 raw.replace(b'qemu', b'board'), raw.replace(crc.encode(), b'1234abcd'),
                 (base/f'GMAC-RX2-{crc}.txt').read_bytes()]
        for row in rows[1:4]:
            cases.extend((raw.replace(row, b''), raw.replace(row, row * 2)))
            for field in row.split()[1:]:
                cases.append(raw.replace(row, row.replace(field, field + b'0')))
        for i in range(1, len(rows)-1):
            cases.append(raw.replace(rows[i]+rows[i+1], rows[i+1]+rows[i]))
        for bad in cases:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                verify_gmac_record(lines, bad, crc, integrated=True)
        start = lines.index('| Contador com associação do RX2 ao cliente de estado | Total |') + 2
        for i in range(start, start+34):
            with self.subTest(row=lines[i]), self.assertRaises(ValueError):
                verify_gmac_record(lines[:i]+lines[i+1:], raw, crc, integrated=True)

    def test_gmac_registration(self):
        crc = '21d1b9a1'
        base = ROOT/'openwrt'
        raw = (base/f'GMAC-IRQ-{crc}.txt').read_bytes()
        lines = (base/f'RELATORIO-{crc}.md').read_text(encoding='utf-8').splitlines()
        verify_gmac_record(lines, raw, crc, registration=True)
        start = lines.index('| GMAC após reabertura da IRQ | Total |')
        for n in range(start, start+41):
            with self.assertRaises(ValueError):
                verify_gmac_record(lines[:n]+lines[n+1:], raw, crc, registration=True)
        rows = raw.splitlines(keepends=True)
        self.assertEqual(len(rows), 10)
        for row in rows:
            for changed in (b'', row*2):
                with self.assertRaises(ValueError):
                    verify_gmac_record(lines, raw.replace(row, changed), crc, registration=True)
        for field in rows[1].split()[1:]:
            with self.assertRaises(ValueError):
                verify_gmac_record(lines, raw.replace(rows[1], rows[1].replace(field, field+b'0')),
                                   crc, registration=True)
        with self.assertRaises(ValueError):
            verify_gmac_record(lines, (base/f'GMAC-OMCC-{crc}.txt').read_bytes(), crc, registration=True)

    def test_csv_header_and_width(self):
        header = ','.join(self.rows[0])
        for text in (header + ',ID', header.replace('ID,', ''), header.replace('ID,', 'Título,'),
                     header + '\nGPON-01', header + '\n' + header + ',extra'):
            with self.subTest(text=text), self.assertRaises(ValueError):
                read_rows(StringIO(text))

    def attempts(self, *entries):
        options = {'Tentativa': '1', 'Data': '2026-12-22', 'Ambiente': 'PC', 'CRC32': 'sem imagem',
                   'Revisão': 'A', 'Equipamento e perfil': 'simulado', 'Limite': 'exemplo',
                   'Observado e unidade': 'DADO_LOCAL', 'Resultado': 'aprovado',
                   'Referência local': 'NAO_ABRIR', 'Próxima ação': ''}
        stream = StringIO()
        write_attempts(self.rows, stream)
        templates = list(csv.DictReader(StringIO(stream.getvalue())))
        formatted = StringIO()
        writer = csv.DictWriter(formatted, ATTEMPT_FIELDS)
        writer.writeheader()
        for number, fields in entries:
            writer.writerow({**templates[number-1], **options, **fields})
        formatted.seek(0)
        return formatted

    def test_attempt_template_has_no_default_observations(self):
        stream = StringIO()
        write_attempts(self.rows, stream)
        data = stream.getvalue()
        self.assertEqual(len(list(csv.DictReader(StringIO(data)))), 29)
        totals, missing = check_attempts(self.rows, StringIO(data))
        self.assertEqual(missing, [task['ID'] for task in self.rows])
        self.assertFalse(any(sum(d.values()) for d in totals.values()))
        self.assertEqual(data, (ROOT/'TENTATIVAS.csv').read_text(encoding='utf-8'))

    def test_attempt_history_keeps_environments_and_outcomes_separate(self):
        log = self.attempts((9, {'Resultado': 'falhou', 'Próxima ação': 'rever o limite'}),
                            (9, {'Tentativa': '2', 'Ambiente': 'QEMU', 'CRC32': 'ab123def'}),
                            (11, {'Ambiente': 'MIPS emulado', 'Resultado': 'inconclusivo', 'Próxima ação': 'rever'}),
                            (22, {'Resultado': 'não aplicável'}), (28, {'Resultado': 'não aplicável'}))
        totals, missing = check_attempts(self.rows, log)
        self.assertEqual(len(missing), 25)
        self.assertEqual(totals['PC']['falhou'], 1)
        self.assertEqual(totals['PC']['não aplicável'], 2)
        self.assertEqual(totals['QEMU']['aprovado'], 1)
        self.assertEqual(totals['MIPS emulado']['inconclusivo'], 1)
        self.assertFalse(sum(totals['placa sem fibra'].values()))
        self.assertFalse(sum(totals['bancada óptica isolada'].values()))

    def test_published_history_matches_image_environments_and_counts(self):
        lines = """O [histórico desta rodada](TENTATIVAS-1234abcd.csv) contém 2 registros para os 2 itens.

| Ambiente de teste | Aprovado | Falhou | Inconclusivo | Não aplicável |
| --- | ---: | ---: | ---: | ---: |
| PC | 1 | 0 | 0 | 0 |
| QEMU | 0 | 1 | 0 | 0 |"""
        run = {'CRC32': '1234abcd', 'Ambiente': 'QEMU', 'Resultado': 'falhou', 'Próxima ação': 'rever'}
        first = (1, {})
        second = (2, run)
        verify_history(lines.splitlines(), self.rows[:2], self.attempts(first, second), '1234abcd')
        for change in ({'CRC32': 'ffffffff'}, {'Ambiente': 'placa sem fibra'}, {'Resultado': 'aprovado'}):
            with self.assertRaises(ValueError):
                verify_history(lines.splitlines(), self.rows[:2],
                               self.attempts(first, (2, {**run, **change})), '1234abcd')
        with self.assertRaises(ValueError):
            verify_history(lines.splitlines(), self.rows[:2], self.attempts(first), '1234abcd')
        with self.assertRaises(ValueError):
            verify_history(lines.replace('2 registros', '3 registros').splitlines(),
                           self.rows[:2], self.attempts(first, second), '1234abcd')

    def test_history_tracks_latest_attempt_even_when_out_of_order(self):
        lines = ['O [histórico desta rodada](TENTATIVAS-1234abcd.csv) contém 3 registros para os 2 itens.',
                 '| Ambiente de teste | Aprovado | Falhou | Inconclusivo | Não aplicável |',
                 '| --- | ---: | ---: | ---: | ---: |', '| PC | 3 | 0 | 0 | 0 |']
        link = '[histórico da RAM 1234abcd](openwrt/TENTATIVAS-1234abcd.csv) registra 3 verificações dos 2 itens em PC'

        def check(day, backlog):
            records = self.attempts((1, {'Data': day}), (1, {'Tentativa': '2', 'Data': '2026-12-18'}), (2, {}))
            verify_history(lines, self.rows[:2], records, '1234abcd', backlog=backlog)

        check('2026-12-22', link)
        for day in ('2026-12-20', '2026-12-23'):
            with self.assertRaisesRegex(ValueError, 'data no backlog'):
                check(day, link)
        for stale in (link + link, link.replace('1234abcd', '87654321'), link.replace('registra 3', 'registra 1')):
            with self.assertRaisesRegex(ValueError, 'total de tentativas'):
                check('2026-12-22', stale)

    def test_summary_keeps_previous_failure_ids_without_free_text(self):
        with TemporaryDirectory() as d:
            log = Path(d)/'attempt.csv'
            log.write_text(self.attempts(
                (18, {'Resultado': 'falhou', 'Próxima ação': 'DADO_LOCAL'}),
                (18, {'Tentativa': '2', 'Ambiente': 'QEMU'}),
                (8, {'Resultado': 'inconclusivo', 'Próxima ação': 'DADO_LOCAL'})
            ).getvalue(), encoding='utf-8')
            output = StringIO()
            with redirect_stdout(output):
                report_attempts(self.rows, log)
            lines = output.getvalue().splitlines()
            self.assertIn('Com falha registrada · GPON-18', lines)
            self.assertIn('Com tentativa inconclusiva · GPON-08', lines)
            self.assertNotIn('DADO_LOCAL', output.getvalue())

    def test_attempts_require_unique_complete_records(self):
        for change in ({'Tentativa': ' 1 '}, {'Data': '2026-02-30'}, {'Ambiente': 'externo'},
                       {'CRC32': '1234'}, {'ID': 'GPON-00'}, {'Critério de aceite': 'DADO_LOCAL'},
                       {'Resultado': 'falhou'}, {'Resultado': 'inconclusivo'}, {'Resultado': 'outro'},
                       {'Resultado': 'não aplicável'}, {'Referência local': ' '}, {'Limite': ''}):
            log = self.attempts((9, {}), (9, {'Tentativa': '2', **change}))
            with self.subTest(change=change), self.assertRaises(ValueError) as caught:
                check_attempts(self.rows, log)
            self.assertNotIn('DADO_LOCAL', str(caught.exception))

    def test_attempt_summary_does_not_print_private_fields(self):
        with TemporaryDirectory() as d:
            log = Path(d)/'attempt.csv'
            log.write_text(self.attempts((9, {})).getvalue(), encoding='utf-8-sig')
            output = StringIO()
            with redirect_stdout(output):
                report_attempts(self.rows, log)
            self.assertIn('1 de 29', output.getvalue())
            self.assertNotIn('DADO_LOCAL', output.getvalue())
            self.assertNotIn('NAO_ABRIR', output.getvalue())
            for raw in (b'DADO_LOCAL', b'\xffDADO_LOCAL', b'"DADO_LOCAL', b'a' * (4*1024*1024+1)):
                log.write_bytes(raw)
                with self.assertRaises(ValueError) as caught:
                    report_attempts(self.rows, log)
                self.assertNotIn('DADO_LOCAL', str(caught.exception))

    def test_matrix_preserves_failures_environments_and_versions(self):
        with TemporaryDirectory() as d:
            log = Path(d)/'attempt.csv'
            entries = (
                (24, {'CRC32': '0123ABcd', 'Ambiente': 'QEMU', 'Resultado': 'falhou',
                      'Próxima ação': 'DADO_LOCAL'}),
                (24, {'Tentativa': '2', 'CRC32': '0123abcd', 'Ambiente': 'QEMU'}),
                (24, {'Tentativa': '3', 'CRC32': '12345678', 'Ambiente': 'QEMU'}),
                (24, {'Tentativa': '4', 'CRC32': '0123abcd', 'Ambiente': 'bancada óptica isolada'}),
                (28, {'Resultado': 'não aplicável'}),
                (8, {'Resultado': 'inconclusivo', 'Próxima ação': 'DADO_LOCAL'}))
            outputs = []
            for order in (entries, reversed(entries)):
                log.write_text(self.attempts(*order).getvalue(), encoding='utf-8-sig')
                with redirect_stdout(StringIO()) as output:
                    report_attempts(self.rows, log, matrix=True)
                outputs.append(output.getvalue())
            self.assertEqual(outputs[0], outputs[1])
            self.assertNotIn('DADO_LOCAL', outputs[0])
            self.assertNotIn('NAO_ABRIR', outputs[0])
            rows = list(csv.DictReader(StringIO(outputs[0]), strict=True))
            self.assertEqual(len(rows), 31)
            self.assertEqual({r['ID'] for r in rows}, {r['ID'] for r in self.rows})
            self.assertEqual(sum(int(r['Tentativas']) for r in rows), len(entries))
            self.assertTrue(all(r['Situação no backlog'].startswith('Aberto') for r in rows))
            self.assertEqual((rows[0]['Tentativas'], rows[0]['CRC32'], rows[0]['Ambiente']), ('0', '', ''))
            self.assertEqual(rows[7]['Inconclusivo'], '1')
            self.assertEqual(rows[-2]['Não aplicável'], '1')
            self.assertEqual([(r['Ambiente'], r['CRC32'], r['Aprovado'], r['Falhou'])
                              for r in rows if r['ID'] == 'GPON-24'],
                             [('QEMU', '0123abcd', '1', '1'), ('QEMU', '12345678', '1', '0'),
                              ('bancada óptica isolada', '0123abcd', '1', '0')])

    def test_matrix_validates_last_row_before_emitting_csv(self):
        with TemporaryDirectory() as d:
            log = Path(d)/'attempt.csv'
            log.write_text(self.attempts((1, {}), (2, {'CRC32': 'DADO_LOCAL'})).getvalue(),
                           encoding='utf-8')
            with redirect_stdout(StringIO()) as output, self.assertRaises(ValueError) as error:
                report_attempts(self.rows, log, matrix=True)
            self.assertEqual(output.getvalue(), '')
            self.assertNotIn('DADO_LOCAL', str(error.exception))

    def test_local_links(self):
        for link in ('#inexistente', 'ROADMAP.md#L1', 'ROADMAP.md#L99999',
                     'BACKLOG.csv.ausente', 'PREPARO.md#inexistente'):
            with self.subTest(link=link), self.assertRaises(ValueError):
                check_links(f'[destino]({link})', self.roadmap)
        with self.assertRaises(ValueError):
            check_links('<a id="gpon-01"></a>' * 2, self.roadmap)

    def test_matching_sections_dependencies_and_fields(self):
        row = self.rows[1]
        for field, value in (('Etapa', self.rows[-1]['Etapa']),
                             ('IDs que fornecem insumos', ''),
                             ('IDs que fornecem insumos', 'GPON-01 | GPON-01'),
                             ('Fontes locais', row['Fontes locais'].split(' | ')[0]),
                             ('Trabalho pendente', row['Critério de aceite']),
                             ('Título', row['Título'][:5])):
            changed = [self.rows[0], {**row, field: value}, *self.rows[2:]]
            with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                validate(changed, self.roadmap, self.md)
        chapter = '## ' + row['Etapa']
        for roadmap, md in ((self.roadmap, self.md.replace(chapter, chapter + ' incorreta')),
                            ([s + ' incorreta' if s == chapter else s for s in self.roadmap], self.md)):
            with self.assertRaisesRegex(ValueError, 'Etapa'):
                validate(self.rows, roadmap, md)

    def test_kernel_identity_belongs_to_the_report(self):
        digest = sha256(b'current notes').hexdigest()
        stale = sha256(b'old notes').hexdigest()
        line = f'As notas do kernel têm SHA-256 `{digest}`. O kit contém exemplos.'
        verify_kernel_notes([line], digest)
        for lines in ([], [line, line], [line.replace(digest, stale), f'Outro artefato `{digest}`'],
                      [line.replace(digest, stale), line]):
            with self.subTest(lines=lines), self.assertRaises(ValueError):
                verify_kernel_notes(lines, digest)

    def test_table_requires_unique_matching_content_and_size(self):
        digest = sha256(b'original').hexdigest()
        line = f'| [kit.zip](kit.zip) | 8 | `{digest}` |'
        verify_table([line], {'kit.zip': b'original'})
        for lines, raw in (([], b'original'), ([line, line], b'original'),
                           ([line], b'modified'), ([line.replace(' 8 ', ' 9 ')], b'original')):
            with self.assertRaises(ValueError):
                verify_table(lines, {'kit.zip': raw})

    def test_protection_table_distinguishes_cutoff_and_reaction(self):
        traces = dict(ensaios={'erro_i2c': dict(eventos=9, parada_controlador_max_us=35,
                      retorno_energia_us=dict(presente_max=29, ausente_max=19),
                      intervalos_us=dict(estabilizacao_min=71, partida_max=129, desligamento_max=54))})
        report = """| Ensaio fictício | Eventos | Estabilização mínima em µs | Partida máxima em µs | Desligamento total máximo em µs | Parada do controlador máxima em µs | Tempo máximo até presença (µs) | Tempo máximo até ausência (µs) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `erro_i2c` | 9 | 71 | 129 | 54 | 35 | 29 | 19 |"""
        verify_protection_table(report.splitlines(), traces)
        for before, after in [('µs', 'ms'), ('54 | 35', '35 | 54'), ('9 | 71', '7 | 71'),
                              ('erro_i2c', 'perda_alimentacao'), ('129', '130'), ('29 | 19', '19 | 29')]:
            with self.assertRaises(ValueError):
                verify_protection_table(report.replace(before, after).splitlines(), traces)

    def test_qemu_tables_preserve_units_sessions_order_and_counts(self):
        rounds = [
            dict(rodada=n, interface='pon0.600', sessao=dict(epoch=n+9, generation=n+1),
                 consultas_dns=2, udp=dict(p50_ns=50200, p95_ns=121900),
                 udp_duplex=dict(mbps_por_sentido=1.2349), tcp_duplex=dict(mbps_por_sentido=12.121))
            for n in (1, 2)
        ]
        fault = dict(motivo='sinal', de=1, para=2, fechamento_ns=1052000, retomada_ns=2134100000)
        summary = dict(rodadas=rounds, falhas=[fault])
        trial = dict(motivo='sinal', gerenciamento=dict(ate_falha=dict(rx=1, tx=0), retomada=dict(rx=2, tx=2)))
        trace = dict(leituras=[dict(fase='publicacao', ns=41516, rx_ativo=True, rx_ocioso=False, tx_ocioso=True),
                               dict(fase='parada', ns=45152, rx_ativo=False, rx_ocioso=True, tx_ocioso=True)])
        text = """| Etapa | Admissão RX e TX | Motor RX | Motor TX | Instante no relógio monotônico do convidado em ns |
| --- | --- | --- | --- | ---: |
| Publicação | Aberta | Ocupado | Ocioso | 41516 |
| Parada | Fechada | Ocioso | Ocioso | 45152 |

| Falha | Pedidos até a falha | Respostas concluídas até a falha | Pedidos na retomada | Respostas na retomada |
| --- | ---: | ---: | ---: | ---: |
| Sinal | 1 | 0 | 2 | 2 |

| Falha simulada | Rodadas | Sessão | Geração | Fechamento em ms | Retomada em s |
| --- | --- | --- | --- | ---: | ---: |
| Sinal | 1 → 2 | 10 → 11 | 2 → 3 | 1,052 | 2,134 |

| Rodada | Interface | Sessão / geração | DNS | Eco p50 em ms | Eco p95 em ms | UDP simultâneo por sentido em Mbit/s | TCP simultâneo por sentido em Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0.600` | 10 / 2 | 2 | 0,050 | 0,122 | 1,235 | 12,121 |
| 2 | `pon0.600` | 11 / 3 | 2 | 0,050 | 0,122 | 1,235 | 12,121 |"""
        lines = text.splitlines()
        verify_qemu_tables(lines, summary, [trial], trace)
        for old, new in [('41516', '45152'), ('Aberta', 'Fechada'), ('em ns', 'em ms'),
                         ('Ocupado | Ocioso', 'Ocioso | Ocupado'), ('Ocioso | 45152', 'Ocupado | 45152'),
                         ('1,052', '1,053'), ('2,134', '2,135'), ('10 / 2', '10 / 3'),
                         ('11 / 3 | 2', '11 / 3 | 3'), ('10 → 11', '11 → 10'),
                         ('Retomada em s', 'Retomada em ms'), ('0,050', '0,500'),
                         ('1,235', '12,121'), ('1 | 0 | 2 | 2', '1 | 1 | 2 | 2')]:
            with self.subTest(old=old), self.assertRaises(ValueError):
                verify_qemu_tables(text.replace(old, new, 1).splitlines(), summary, [trial], trace)
        for bad in [lines[:-1], lines + lines, lines + lines[-1:], lines[:-2] + lines[-2:][::-1]]:
            with self.assertRaises(ValueError):
                verify_qemu_tables(bad, summary, [trial], trace)
        for bad in [[], [trial, trial], [dict(trial, motivo='isolamento')]]:
            with self.assertRaises(ValueError):
                verify_qemu_tables(lines, summary, bad, trace)

    def test_queue_readbacks_bracket_the_first_grant(self):
        trace = {'leituras': [dict(ns=t) for t in (1, 2, 3, 4, 5, 50)]}
        paths = [dict(binding='a', ready=t, dns=[(t+2, 1), (t+3, 1)]) for t in (10, 20, 30)]
        paths.append(dict(binding='b', ready=60))
        verify_queue_window(trace, 'a', paths)
        for i, change in ((0, dict(ready=4)), (1, dict(binding='b')), (2, dict(ready=51)),
                          (2, dict(dns=[(32, 1), (50, 1)])), (3, dict(binding='a')),
                          (3, dict(ready=49))):
            bad = [*paths]
            bad[i] = dict(paths[i], **change)
            with self.assertRaises(ValueError):
                verify_queue_window(trace, 'a', bad)

    def test_kit_requires_exact_manifest_and_files(self):
        files = {'SHA256SUMS': b'manifest', 'file': b'content'}
        def pack(entries):
            raw = BytesIO()
            with ZipFile(raw, 'w', compression=ZIP_DEFLATED) as archive:
                for path, value in entries.items():
                    archive.writestr('kit/'+path, value)
            return raw.getvalue()
        verify_kit(pack(files), 'kit', files)
        for changed in (dict(files, file=b'wrong!!'), dict(files, SHA256SUMS=b'previous'),
                        dict(files, extra=b''), {'file': b'content'}, {'SHA256SUMS': b'manifest', 'other': b'content'}):
            with self.assertRaises(ValueError):
                verify_kit(pack(changed), 'kit', files)


if __name__ == '__main__':
    unittest.main()
