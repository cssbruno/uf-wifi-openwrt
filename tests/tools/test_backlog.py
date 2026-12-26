"""Offline tests for the backlog and the attempt records. Does not require a firmware build."""
from contextlib import redirect_stdout
import csv
from io import StringIO
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON

from check_backlog import (PLANNING, ATTEMPT_FIELDS, check_attempts, check_links, pending_table, read_rows,
                           report_attempts, show_item, validate, verify_inconclusive, verify_pending, write_attempts)


class Evidence(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with (PLANNING/'BACKLOG.csv').open(encoding='utf-8', newline='') as src:
            cls.rows = read_rows(src)
        cls.roadmap = (PLANNING/'ROADMAP.md').read_text(encoding='utf-8').splitlines()
        cls.md = (PLANNING/'BACKLOG.md').read_text(encoding='utf-8')

    def test_backlog_and_stale_references(self):
        rows, roadmap, md = self.rows, self.roadmap, self.md
        self.assertEqual(validate(rows, roadmap, md), sum(bool(r['Result']) for r in rows))
        for field, value in (('Result', ''), ('Origin', 'ROADMAP.md#L1'),
                             ('Current evidence', 'Missing'), ('Local sources', 'missing.py'),
                             ('Last attempt', '2026-02-30')):
            with self.subTest(field=field), self.assertRaises(ValueError):
                validate([{**rows[0], field: value}, *rows[1:]], roadmap, md)
        with self.assertRaises(ValueError):
            validate(rows, roadmap + ['- [ ] Open item without an entry'], md)

    def test_inconclusive_index_names_direct_uses(self):
        verify_inconclusive(self.md, self.rows)
        entry = next(line for line in self.md.splitlines() if line.startswith('| [GPON-'))
        for bad in (entry + '\n' + entry, entry.replace('[GPON-', '[GPON-X', 1), entry.rsplit(' | ', 1)[0] + ' |  |'):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                verify_inconclusive(self.md.replace(entry, bad), self.rows)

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
            deps = [p for p in row['Input IDs'].split(' | ') if p]
            self.assertEqual(int(level), 1 + max((levels[k] for k in deps), default=0))
            self.assertNotIn(key, levels)
            self.assertEqual(title, row['Title'])
            self.assertTrue(priority.startswith(row['Suggested priority']))
            self.assertEqual('conditional' in priority, key in ('GPON-22', 'GPON-28'))
            self.assertEqual(sources, ', '.join(f'[{k[-2:]}](#{k.lower()})' for k in deps) or '—')
            levels[key] = int(level)
        self.assertEqual([k for k in levels if levels[k] == 1], ['GPON-01', 'GPON-08', 'GPON-19'])
        self.assertEqual(levels['GPON-29'], 16)

    def test_pending_recomputes_when_an_input_closes(self):
        rows = [{**r, 'Status': 'Done'} if r['ID'] == 'GPON-08' else r for r in self.rows]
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
            self.assertIn(row['Title'], result)
            for field in ('Work remaining', 'Preparation without serial', 'Acceptance criterion', 'Evidence to keep'):
                self.assertIn(row[field], result)
            affected = [s for s in result.splitlines() if s.startswith('Used ')]
            self.assertEqual(len(affected), 2)
            for other in self.rows:
                direct = row['ID'] in other['Input IDs'].split(' | ')
                self.assertEqual(other['ID'] in affected[0], direct)
                if direct or other == row:
                    self.assertNotIn(other['ID'], affected[1])
        buf = StringIO()
        with redirect_stdout(buf):
            show_item(self.rows, 'GPON-17')
        self.assertIn('Used indirectly by · GPON-21, GPON-22, GPON-24, GPON-25, GPON-26, GPON-27, GPON-29\n',
                      buf.getvalue())
        for key in ('', 'GPON-00', 'GPON-30', '17'):
            buf = StringIO()
            with redirect_stdout(buf), self.assertRaises(ValueError):
                show_item(self.rows, key)
            self.assertEqual(buf.getvalue(), '')

    def test_csv_header_and_width(self):
        header = ','.join(self.rows[0])
        for text in (header + ',ID', header.replace('ID,', ''), header.replace('ID,', 'Title,'),
                     header + '\nGPON-01', header + '\n' + header + ',extra'):
            with self.subTest(text=text), self.assertRaises(ValueError):
                read_rows(StringIO(text))

    def attempts(self, *entries):
        options = {'Attempt': '1', 'Date': '2026-12-22', 'Environment': 'PC', 'CRC32': 'no image',
                   'Revision': 'A', 'Equipment and profile': 'simulated', 'Limit': 'example',
                   'Observation and unit': 'LOCAL_DATA', 'Result': 'passed',
                   'Local reference': 'DO_NOT_OPEN', 'Next action': ''}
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
        self.assertEqual(data, (PLANNING/'ATTEMPTS.csv').read_text(encoding='utf-8'))

    def test_attempt_history_keeps_environments_and_outcomes_separate(self):
        log = self.attempts((9, {'Result': 'failed', 'Next action': 'review the limit'}),
                            (9, {'Attempt': '2', 'Environment': 'QEMU', 'CRC32': 'ab123def'}),
                            (11, {'Environment': 'Emulated MIPS', 'Result': 'inconclusive', 'Next action': 'review'}),
                            (22, {'Result': 'not applicable'}), (28, {'Result': 'not applicable'}))
        totals, missing = check_attempts(self.rows, log)
        self.assertEqual(len(missing), 25)
        self.assertEqual(totals['PC']['failed'], 1)
        self.assertEqual(totals['PC']['not applicable'], 2)
        self.assertEqual(totals['QEMU']['passed'], 1)
        self.assertEqual(totals['Emulated MIPS']['inconclusive'], 1)
        self.assertFalse(sum(totals['Board without fiber'].values()))
        self.assertFalse(sum(totals['Isolated optical bench'].values()))

    def test_summary_keeps_previous_failure_ids_without_free_text(self):
        with TemporaryDirectory() as d:
            log = Path(d)/'attempt.csv'
            log.write_text(self.attempts(
                (18, {'Result': 'failed', 'Next action': 'LOCAL_DATA'}),
                (18, {'Attempt': '2', 'Environment': 'QEMU'}),
                (8, {'Result': 'inconclusive', 'Next action': 'LOCAL_DATA'})
            ).getvalue(), encoding='utf-8')
            output = StringIO()
            with redirect_stdout(output):
                report_attempts(self.rows, log)
            lines = output.getvalue().splitlines()
            self.assertIn('With a recorded failure · GPON-18', lines)
            self.assertIn('With an inconclusive attempt · GPON-08', lines)
            self.assertNotIn('LOCAL_DATA', output.getvalue())

    def test_attempts_require_unique_complete_records(self):
        for change in ({'Attempt': '1'}, {'Attempt': ' 1 '}, {'Date': '2026-02-30'}, {'Environment': 'external'},
                       {'CRC32': '1234'}, {'ID': 'GPON-00'}, {'Acceptance criterion': 'LOCAL_DATA'},
                       {'Result': 'failed'}, {'Result': 'inconclusive'}, {'Result': 'other'},
                       {'Result': 'not applicable'}, {'Local reference': ' '}, {'Limit': ''}):
            log = self.attempts((9, {}), (9, {'Attempt': '2', **change}))
            with self.subTest(change=change), self.assertRaises(ValueError) as caught:
                check_attempts(self.rows, log)
            self.assertNotIn('LOCAL_DATA', str(caught.exception))

    def test_attempt_summary_does_not_print_private_fields(self):
        with TemporaryDirectory() as d:
            log = Path(d)/'attempt.csv'
            log.write_text(self.attempts((9, {})).getvalue(), encoding='utf-8-sig')
            output = StringIO()
            with redirect_stdout(output):
                report_attempts(self.rows, log)
            self.assertIn('1 of 29', output.getvalue())
            self.assertNotIn('LOCAL_DATA', output.getvalue())
            self.assertNotIn('DO_NOT_OPEN', output.getvalue())
            for raw in (b'LOCAL_DATA', b'\xffLOCAL_DATA', b'"LOCAL_DATA', b'a' * (4*1024*1024+1)):
                log.write_bytes(raw)
                with self.assertRaises(ValueError) as caught:
                    report_attempts(self.rows, log)
                self.assertNotIn('LOCAL_DATA', str(caught.exception))

    def test_matrix_preserves_failures_environments_and_versions(self):
        with TemporaryDirectory() as d:
            log = Path(d)/'attempt.csv'
            entries = (
                (24, {'CRC32': '0123ABcd', 'Environment': 'QEMU', 'Result': 'failed',
                      'Next action': 'LOCAL_DATA'}),
                (24, {'Attempt': '2', 'CRC32': '0123abcd', 'Environment': 'QEMU'}),
                (24, {'Attempt': '3', 'CRC32': '12345678', 'Environment': 'QEMU'}),
                (24, {'Attempt': '4', 'CRC32': '0123abcd', 'Environment': 'Isolated optical bench'}),
                (28, {'Result': 'not applicable'}),
                (8, {'Result': 'inconclusive', 'Next action': 'LOCAL_DATA'}))
            outputs = []
            for order in (entries, reversed(entries)):
                log.write_text(self.attempts(*order).getvalue(), encoding='utf-8-sig')
                with redirect_stdout(StringIO()) as output:
                    report_attempts(self.rows, log, matrix=True)
                outputs.append(output.getvalue())
            self.assertEqual(outputs[0], outputs[1])
            self.assertNotIn('LOCAL_DATA', outputs[0])
            self.assertNotIn('DO_NOT_OPEN', outputs[0])
            rows = list(csv.DictReader(StringIO(outputs[0]), strict=True))
            self.assertEqual(len(rows), 31)
            self.assertEqual({r['ID'] for r in rows}, {r['ID'] for r in self.rows})
            self.assertEqual(sum(int(r['Attempts']) for r in rows), len(entries))
            self.assertTrue(all(r['Backlog status'].startswith('Open') for r in rows))
            self.assertEqual((rows[0]['Attempts'], rows[0]['CRC32'], rows[0]['Environment']), ('0', '', ''))
            self.assertEqual(rows[7]['Inconclusive'], '1')
            self.assertEqual(rows[-2]['Not applicable'], '1')
            self.assertEqual([(r['Environment'], r['CRC32'], r['Passed'], r['Failed'])
                              for r in rows if r['ID'] == 'GPON-24'],
                             [('QEMU', '0123abcd', '1', '1'), ('QEMU', '12345678', '1', '0'),
                              ('Isolated optical bench', '0123abcd', '1', '0')])

    def test_matrix_validates_last_row_before_emitting_csv(self):
        with TemporaryDirectory() as d:
            log = Path(d)/'attempt.csv'
            log.write_text(self.attempts((1, {}), (2, {'CRC32': 'LOCAL_DATA'})).getvalue(),
                           encoding='utf-8')
            with redirect_stdout(StringIO()) as output, self.assertRaises(ValueError) as error:
                report_attempts(self.rows, log, matrix=True)
            self.assertEqual(output.getvalue(), '')
            self.assertNotIn('LOCAL_DATA', str(error.exception))

    def test_local_links(self):
        for link in ('#missing', 'ROADMAP.md#L1', 'ROADMAP.md#L99999',
                     'BACKLOG.csv.missing', '../bench/PREPARATION.md#missing'):
            with self.subTest(link=link), self.assertRaises(ValueError):
                check_links(f'[target]({link})', self.roadmap)
        with self.assertRaises(ValueError):
            check_links('<a id="gpon-01"></a>' * 2, self.roadmap)

    def test_matching_sections_dependencies_and_fields(self):
        row = self.rows[1]
        for field, value in (('Stage', self.rows[-1]['Stage']),
                             ('Input IDs', ''),
                             ('Input IDs', 'GPON-01 | GPON-01'),
                             ('Local sources', row['Local sources'].split(' | ')[0]),
                             ('Work remaining', row['Acceptance criterion']),
                             ('Title', row['Title'][:5])):
            changed = [self.rows[0], {**row, field: value}, *self.rows[2:]]
            with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                validate(changed, self.roadmap, self.md)
        chapter = '## ' + row['Stage']
        for roadmap, md in ((self.roadmap, self.md.replace(chapter, chapter + ' wrong')),
                            ([s + ' wrong' if s == chapter else s for s in self.roadmap], self.md)):
            with self.assertRaisesRegex(ValueError, 'stage'):
                validate(self.rows, roadmap, md)

if __name__ == '__main__':
    unittest.main()
