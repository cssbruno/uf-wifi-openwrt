"""Check the 29 backlog items against the roadmap, and local attempt records against the items."""
import argparse
import csv
from datetime import date
from graphlib import TopologicalSorter
from io import StringIO
import os
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
PLANNING = ROOT/'docs/planning'
FIELDS = ('ID', 'Title', 'Stage', 'Suggested priority', 'Status', 'Type',
          'Input IDs', 'Resources or data needed', 'Current evidence',
          'Preparation without serial', 'Work remaining', 'Acceptance criterion', 'Evidence to keep',
          'Original requirement', 'Origin', 'Local sources', 'Owner', 'Last attempt',
          'Result', 'Evidence reference')


def require(ok, item, detail):
    if not ok:
        raise ValueError(f'{item} · {detail}')


def read_rows(src):
    reader = csv.DictReader(src, strict=True)
    header = reader.fieldnames or []
    require(len(header) == len(FIELDS) and set(header) == set(FIELDS),
            'CSV', 'Incomplete, unknown or repeated header')
    rows = []
    for n, row in enumerate(reader, 2):
        require(None not in row and None not in row.values(), f'CSV {n}', 'Incomplete or extra line')
        rows.append(row)
    return rows


ATTEMPT_KEYS = ('ID', 'Title', 'Acceptance criterion', 'Evidence to keep')
ATTEMPT_FIELDS = (*ATTEMPT_KEYS, 'Attempt', 'Date', 'Environment', 'CRC32', 'Revision',
                  'Equipment and profile', 'Limit', 'Observation and unit', 'Result',
                  'Local reference', 'Next action')
ENVIRONMENTS = ('PC', 'Emulated MIPS', 'QEMU', 'Board without fiber', 'Isolated optical bench')
OUTCOMES = ('passed', 'failed', 'inconclusive', 'not applicable')


def write_attempts(rows, dst):
    """A fresh copy of the criteria only. Never pre-fill an observation."""
    writer = csv.DictWriter(dst, fieldnames=ATTEMPT_FIELDS, quoting=csv.QUOTE_ALL, lineterminator='\n')
    writer.writeheader()
    for row in rows:
        writer.writerow({key: row[key] for key in ATTEMPT_KEYS})


def check_attempts(rows, src, *, groups=None, problems=None):
    """Validate the log without opening evidence references or returning free text."""
    reader = csv.DictReader(src, strict=True)
    fields = reader.fieldnames or []
    require(len(fields) == len(ATTEMPT_FIELDS) and set(fields) == set(ATTEMPT_FIELDS),
            'Attempts', 'Missing, unknown or repeated columns')
    tasks = {row['ID']: row for row in rows}
    recorded, seen = set(), set()
    totals = {env: dict.fromkeys(OUTCOMES, 0) for env in ENVIRONMENTS}
    for index, row in enumerate(reader, 2):
        label = f'Record {index}'
        require(None not in row and None not in row.values(), label, 'Incomplete or extra columns')
        task = tasks.get(row['ID'])
        require(task and all(row[k] == task[k] for k in ATTEMPT_KEYS),
                label, 'ID or criteria differ from the backlog')
        if not any(row[k] for k in ATTEMPT_FIELDS[len(ATTEMPT_KEYS):]):
            continue
        for field in ATTEMPT_FIELDS[len(ATTEMPT_KEYS):]:
            if field != 'Next action':
                require(row[field].strip(), label, 'Missing field · ' + field)
        key = (task['ID'], row['Attempt'].strip())
        require(key not in seen, label, 'Repeated attempt for the same item')
        seen.add(key)
        try:
            day = date.fromisoformat(row['Date']).isoformat()
        except ValueError:
            day = None
        require(day == row['Date'], label, 'Invalid date')
        require(row['CRC32'] == 'no image' or re.fullmatch(r'[a-fA-F0-9]{8}', row['CRC32']),
                label, 'Invalid CRC32')
        env, outcome = row['Environment'], row['Result']
        require(env in ENVIRONMENTS and outcome in OUTCOMES, label, 'Unknown environment or result')
        if outcome == 'not applicable':
            require('conditional' in task['Status'], label, 'A required item cannot be waived')
        if outcome in ('failed', 'inconclusive'):
            require(row['Next action'].strip(), label, 'Say how to proceed')
        if problems is not None and outcome in problems:
            problems[outcome].add(task['ID'])
        recorded.add(task['ID'])
        totals[env][outcome] += 1
        if groups is not None:
            by_image = groups.setdefault(task['ID'], {})
            group = (env, row['CRC32'].lower())
            if group not in by_image:
                by_image[group] = dict.fromkeys(OUTCOMES, 0)
            by_image[group][outcome] += 1
    return totals, [k for k in tasks if k not in recorded]


def write_matrix(rows, groups, dst):
    """Use only the public task list, validated versions and counts. Never infer acceptance."""
    writer = csv.writer(dst, quoting=csv.QUOTE_ALL, lineterminator='\n')
    writer.writerow(['ID', 'Title', 'Backlog status', 'Environment', 'CRC32', 'Attempts',
                     *(key.capitalize() for key in OUTCOMES)])
    for task in rows:
        fields = [task['ID'], task['Title'], task['Status']]
        results = groups.get(task['ID'])
        if not results:
            writer.writerow([*fields, '', '', 0, *(0 for _ in OUTCOMES)])
            continue
        for env, crc in sorted(results, key=lambda key: (ENVIRONMENTS.index(key[0]), key[1])):
            counts = results[env, crc]
            writer.writerow([*fields, env, crc, sum(counts.values()), *(counts[k] for k in OUTCOMES)])


def report_attempts(rows, path, *, matrix=False):
    # Validate the entire file before producing any output. The input may
    # contain private notes, references and equipment identifiers.
    groups = {} if matrix else None
    problems = {'failed': set(), 'inconclusive': set()}
    try:
        if not path.is_file():
            raise ValueError('Invalid attempts file')
        with path.open('rb') as src:
            data = src.read(4 * 1024 * 1024 + 1)
        if len(data) > 4 * 1024 * 1024:
            raise ValueError('Attempts file larger than 4 MiB')
        totals, missing = check_attempts(rows, StringIO(data.decode('utf-8-sig'), newline=''), groups=groups, problems=problems)
    except (OSError, UnicodeError, csv.Error):
        raise ValueError('Unreadable attempts file or invalid CSV') from None
    if matrix:
        write_matrix(rows, groups, sys.stdout)
        return
    print(f'{len(rows) - len(missing)} of {len(rows)} items with a recorded attempt')
    for env, counts in totals.items():
        if sum(counts.values()):
            print(env, '·', ' · '.join(f'{key} {count}' for key, count in counts.items()))
    for outcome, label in (('failed', 'With a recorded failure'), ('inconclusive', 'With an inconclusive attempt')):
        affected = [task['ID'] for task in rows
                    if task['ID'] in problems[outcome]]
        if affected:
            print(label, '·', ', '.join(affected))
    if missing:
        print('Without an attempt in the file ·', ', '.join(missing))
    print('The check keeps the history and does not change the status in the backlog.')


def inputs_of(row):
    return row['Input IDs'].split(' | ') if row['Input IDs'] else []


def consumers(rows, key):
    return [row['ID'] for row in rows if key in inputs_of(row)]


def pending_table(rows):
    """Order open work by input depth, then priority and ID. Never infer closure from test counts."""
    tasks = {r['ID']: r for r in rows if r['Status'].startswith('Open')}
    inputs = {k: [p for p in inputs_of(r) if p in tasks] for k, r in tasks.items()}
    depth = {}
    for key in TopologicalSorter(inputs).static_order():
        depth[key] = 1 + max((depth[p] for p in inputs[key]), default=0)
    lines = ['| Order | Item | Priority | Open item | Inputs still open |',
             '| ---: | --- | --- | --- | --- |']
    for key in sorted(tasks, key=lambda k: (depth[k], tasks[k]['Suggested priority'], k)):
        row = tasks[key]
        priority = row['Suggested priority']
        if 'conditional' in row['Status']:
            priority += ' · conditional'
        links = ', '.join(f'[{p[-2:]}](#{p.lower()})' for p in inputs[key]) or '—'
        lines.append(f"| {depth[key]} | [{key}](#{key.lower()}) | {priority} | {row['Title']} | {links} |")
    return '\n'.join(lines)


def verify_pending(backlog, rows):
    title = '## Open items by dependency order'
    require(backlog.splitlines().count(title) == 1, 'Open items', 'Missing or repeated section')
    section = backlog.split(title, 1)[1].split('\n## ', 1)[0]
    table = '\n'.join(line for line in section.splitlines() if line.lstrip().startswith('|'))
    require(table == pending_table(rows) and table in section,
            'Open items', 'Compare with the list that --open prints')


def show_item(rows, key):
    """Use only the checked public records. A dependency does not imply acceptance."""
    tasks = {row['ID']: row for row in rows}
    require(key in tasks, 'Item', 'Use an ID from GPON-01 to GPON-29')
    task = tasks[key]
    direct = consumers(rows, key)
    seen = set(direct)
    pending = direct.copy()
    while pending:
        for child in consumers(rows, pending.pop()):
            if child not in seen:
                seen.add(child)
                pending.append(child)
    indirect = [k for k in tasks if k in seen and k not in direct]
    print(key, '·', task['Title'])
    print(task['Stage'], '·', task['Suggested priority'], '·', task['Status'])
    print('Direct inputs ·', ', '.join(inputs_of(task)) or 'None')
    print('Used directly by ·', ', '.join(direct) or 'None')
    print('Used indirectly by ·', ', '.join(indirect) or 'None')
    for field in ('Resources or data needed', 'Preparation without serial', 'Work remaining',
                  'Acceptance criterion', 'Evidence to keep', 'Result', 'Evidence reference'):
        if task[field]:
            print(field, '·', task[field])


def sections(lines):
    """Associate each line with its numbered roadmap section."""
    current = None
    for line in lines:
        if line.startswith('## '):
            current = line[3:] if re.match(r'^## [1-7]\. ', line) else None
        yield current


def check_links(backlog, roadmap):
    anchors = re.findall(r'<a id="([^"]+)"></a>', backlog)
    unique = set(anchors)
    require(len(anchors) == len(unique), 'Backlog', 'Repeated anchor')
    headings = {}
    for link in set(re.findall(r'\]\(([^)]+)\)', backlog)):
        path, _, anchor = link.partition('#')
        if not path:
            require(anchor in unique, 'Backlog', f'Missing anchor · {link}')
            continue
        if path.startswith(('https://', 'http://')):
            continue
        target = (PLANNING/path).resolve()
        require(target.is_relative_to(ROOT) and target.is_file(), 'Backlog', f'Missing file · {link}')
        if not anchor:
            continue
        if path == 'ROADMAP.md' and re.fullmatch(r'L[1-9]\d*', anchor):
            line = int(anchor[1:])
            require(line <= len(roadmap) and roadmap[line-1][:6] in ('- [ ] ', '- [x] '),
                    'Backlog', f'Missing requirement · {link}')
            continue
        if target not in headings:
            titles = re.findall(r'^#+ (.+)$', target.read_text(encoding='utf-8'), re.M)
            headings[target] = {re.sub(r'[^\w -]', '', title.lower()).replace(' ', '-') for title in titles}
        require(anchor in headings[target], 'Backlog', f'Missing section · {link}')


def validate(rows, roadmap, backlog):
    check_links(backlog, roadmap)
    phases = list(sections(roadmap))
    anchored = set(re.findall(r'<a id="(gpon-\d{2})"></a>\n\n### (GPON-\d{2}) · ', backlog))
    blocks = re.findall(r'^### (GPON-\d{2}) · (.*?)(?=\n\n(?:<a id=|## )|\Z)', backlog, re.S | re.M)
    lines = backlog.splitlines()
    groups = [group for line, group in zip(lines, sections(lines)) if line.startswith('### GPON-')]
    ids = [f'GPON-{n:02d}' for n in range(1, 30)]
    require([k for k, _ in blocks] == ids and [r['ID'] for r in rows] == ids and len(groups) == len(ids),
            'Backlog', 'One entry and one row per ID, in roadmap order')
    dependencies, sources = {}, set()
    attempts = 0
    for row, (key, block), group in zip(rows, blocks, groups):
        require(None not in row and None not in row.values(), key, 'Incomplete CSV row')
        match = re.fullmatch(r'ROADMAP\.md#L([1-9]\d*)', row['Origin'])
        require(match and f"[Roadmap, line {match[1]}]({match[0]})" in block, key, 'The origin differs')
        line = int(match[1])
        require(line <= len(roadmap) and line not in sources, key, 'Missing or repeated line')
        require(group and group == row['Stage'] == phases[line-1], key, 'The stage differs from the roadmap')
        sources.add(line)
        task = roadmap[line-1]
        require(task[:6] in ('- [ ] ', '- [x] ') and task[6:] == row['Original requirement'],
                key, 'The requirement differs from the roadmap')
        require(task.startswith('- [ ]') == row['Status'].startswith('Open'),
                key, 'The status differs from the roadmap')
        body = block.splitlines()
        require(body and body[0] == row['Title'] and
                (key.lower(), key) in anchored, key, 'The title or the anchor differs')
        for col, label in (('Current evidence', ''), ('Preparation without serial', 'Without serial'),
                           ('Work remaining', 'Still to do'), ('Acceptance criterion', 'Acceptance'),
                           ('Evidence to keep', 'Evidence')):
            prefix = f'- **{label}** — ' if label else ''
            require(row[col] and prefix + row[col] in body, key, col)
        # Links are relative to the backlog; the CSV lists paths from the root.
        local = [os.path.relpath(PLANNING/s, ROOT) for s in re.findall(r'\]\(([^)#]+)\)', block)
                 if not s.startswith(('https://', 'http://'))]
        require(local == row['Local sources'].split(' | '), key, 'The sources differ')
        deps = inputs_of(row)
        require(len(deps) == len(set(deps)) and all(dep in ids for dep in deps),
                key, 'Unknown or repeated dependency')
        links = ', '.join(f'[{dep}](#{dep.lower()})' for dep in deps)
        inputs = (links + ' · ' if links else '') + row['Resources or data needed']
        header = f"**{row['Suggested priority']}** · {row['Type']} · **Inputs** — {inputs}"
        require(header in body, key, 'The priority, type or inputs differ')
        dependencies[key] = deps
        result, ref = row['Result'], row['Evidence reference']
        when = row['Last attempt']
        if not (result or ref or when):
            continue
        require(result and ref and when and date.fromisoformat(when).isoformat() == when,
                key, 'Incomplete attempt record')
        attempts += 1
    require(all(i in sources for i, line in enumerate(roadmap, 1) if line.startswith('- [ ] ')),
            'Roadmap', 'Open item without an ID')
    TopologicalSorter(dependencies).prepare()
    return attempts


def verify_inconclusive(backlog, rows):
    """Each item of the index of inconclusive results names the items that use its result."""
    known = {row['ID'] for row in rows}
    overview = backlog.partition('## Index of open items')[0]
    entries = [line.split(' | ') for line in overview.splitlines() if line.startswith('| [GPON-')]
    keys = [fields[0][3:10] for fields in entries]
    require(keys == sorted(set(keys)) and known.issuperset(keys), 'Index', 'Unknown, repeated or unsorted item')
    for key, fields in zip(keys, entries):
        links = ', '.join(f'[{k}](#{k.lower()})' for k in consumers(rows, key))
        require(len(fields) == 3 and fields[0] == f'| [{key}](#{key.lower()})' and fields[1].strip()
                and fields[2] == links + ' |', key, 'The index entry or its direct uses differ')


def main():
    parser = argparse.ArgumentParser(description='Check the backlog and local attempt records.')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--item', metavar='GPON-NN', type=str.upper,
                      help='Show the preparation, acceptance, inputs and the items that use the result')
    mode.add_argument('--open', action='store_true',
                      help='Print the Markdown table of open items in dependency order')
    mode.add_argument('--template', action='store_true',
                      help='Print a CSV template without results, one row per criterion')
    mode.add_argument('--attempts', type=Path, metavar='CSV',
                      help='Check local records and summarize them by environment without printing the observations')
    mode.add_argument('--matrix', type=Path, metavar='CSV',
                      help='Print a CSV by item, environment and version that keeps failures and items without attempts')
    args = parser.parse_args()
    with (PLANNING/'BACKLOG.csv').open(encoding='utf-8', newline='') as src:
        rows = read_rows(src)
    roadmap = (PLANNING/'ROADMAP.md').read_text(encoding='utf-8').splitlines()
    backlog = (PLANNING/'BACKLOG.md').read_text(encoding='utf-8')
    count = validate(rows, roadmap, backlog)
    if args.open:
        print(pending_table(rows))
        return
    verify_pending(backlog, rows)
    verify_inconclusive(backlog, rows)
    if args.item is not None:
        show_item(rows, args.item)
        return
    if args.template:
        write_attempts(rows, sys.stdout)
        return
    if args.matrix:
        report_attempts(rows, args.matrix, matrix=True)
        return
    print(f'{len(rows)} consistent items · {count} with a recorded result')
    if args.attempts:
        report_attempts(rows, args.attempts)
    print('This check covers documents only, not physical tests.')


if __name__ == '__main__':
    try:
        main()
    except (KeyError, ValueError, OSError, csv.Error) as exc:
        raise SystemExit(f'Backlog check failed · {exc}') from None
