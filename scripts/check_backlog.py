"""Check the 29 bench records against the roadmap and published local evidence."""
import argparse
import csv
from datetime import date
from graphlib import TopologicalSorter
from hashlib import sha256
from io import BytesIO, StringIO
import json
import os
from pathlib import Path
import re
import sys
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
PLANNING = ROOT/'docs/planning'
REPORTS = ROOT/'docs/reports'
FIELDS = ('ID', 'Título', 'Etapa', 'Prioridade sugerida', 'Situação', 'Tipo',
          'IDs que fornecem insumos', 'Recursos ou dados necessários', 'Evidência atual',
          'Preparo sem serial', 'Trabalho pendente', 'Critério de aceite', 'Evidência a guardar',
          'Requisito original', 'Origem', 'Fontes locais', 'Responsável', 'Data da última tentativa',
          'Resultado', 'Referência da evidência')


def require(ok, item, detail):
    if not ok:
        raise ValueError(f'{item} · {detail}')


def read_rows(src):
    reader = csv.DictReader(src, strict=True)
    header = reader.fieldnames or []
    require(len(header) == len(FIELDS) and set(header) == set(FIELDS),
            'CSV', 'Cabeçalho incompleto, desconhecido ou repetido')
    rows = list(reader)
    for n, row in enumerate(rows, 2):
        require(None not in row and None not in row.values(), f'CSV {n}', 'Linha incompleta ou excedente')
    return rows


ATTEMPT_KEYS = ('ID', 'Título', 'Critério de aceite', 'Evidência a guardar')
ATTEMPT_FIELDS = (*ATTEMPT_KEYS, 'Tentativa', 'Data', 'Ambiente', 'CRC32', 'Revisão',
                  'Equipamento e perfil', 'Limite', 'Observado e unidade', 'Resultado',
                  'Referência local', 'Próxima ação')
ENVIRONMENTS = ('PC', 'MIPS emulado', 'QEMU', 'placa sem fibra', 'bancada óptica isolada')
OUTCOMES = ('aprovado', 'falhou', 'inconclusivo', 'não aplicável')
# The records keep their Portuguese values. The English documents show these names.
SHOWN = {'MIPS emulado': 'Emulated MIPS', 'placa sem fibra': 'Board without fiber',
         'bancada óptica isolada': 'Isolated optical bench', 'subida': 'upstream', 'descida': 'downstream',
         'antes': 'before', 'depois': 'after',
         'sinal': 'Signal', 'alimentação': 'Power', 'isolamento': 'Isolation', 'prazo de supervisão': 'Supervision deadline'}


def write_attempts(rows, dst):
    """A fresh copy of the criteria only. Never pre-fill an observation."""
    writer = csv.DictWriter(dst, fieldnames=ATTEMPT_FIELDS, quoting=csv.QUOTE_ALL, lineterminator='\n')
    writer.writeheader()
    for row in rows:
        writer.writerow({key: row[key] for key in ATTEMPT_KEYS})


def check_attempts(rows, src, *, image=None, groups=None, latest=None):
    """Validate the log without opening evidence references or returning free text."""
    reader = csv.DictReader(src, strict=True)
    fields = reader.fieldnames or []
    require(len(fields) == len(ATTEMPT_FIELDS) and set(fields) == set(ATTEMPT_FIELDS),
            'Tentativas', 'Colunas ausentes, desconhecidas ou repetidas')
    tasks = {row['ID']: row for row in rows}
    recorded, seen = set(), set()
    totals = {env: dict.fromkeys(OUTCOMES, 0) for env in ENVIRONMENTS}
    for index, row in enumerate(reader, 2):
        label = f'Registro {index}'
        require(None not in row and None not in row.values(), label, 'Colunas incompletas ou excedentes')
        task = tasks.get(row['ID'])
        require(task and all(row[k] == task[k] for k in ATTEMPT_KEYS),
                label, 'ID ou critérios diferentes do backlog')
        if not any(row[k] for k in ATTEMPT_FIELDS[len(ATTEMPT_KEYS):]):
            continue
        for field in ATTEMPT_FIELDS[len(ATTEMPT_KEYS):]:
            if field != 'Próxima ação':
                require(row[field].strip(), label, 'Campo ausente · ' + field)
        key = (task['ID'], row['Tentativa'].strip())
        require(key not in seen, label, 'Tentativa repetida para o mesmo item')
        seen.add(key)
        try:
            day = date.fromisoformat(row['Data']).isoformat()
        except ValueError:
            day = None
        require(day == row['Data'], label, 'Data inválida')
        require(row['CRC32'] == 'sem imagem' or re.fullmatch(r'[a-fA-F0-9]{8}', row['CRC32']),
                label, 'CRC32 inválido')
        env, outcome = row['Ambiente'], row['Resultado']
        require(env in ENVIRONMENTS and outcome in OUTCOMES, label, 'Ambiente ou resultado desconhecido')
        if image is not None:
            require(row['CRC32'] in (image, 'sem imagem'), label, 'Outra versão de RAM')
            require(env in ('PC', 'MIPS emulado', 'QEMU'), label, 'Ambiente fora da rodada de software')
        if outcome == 'não aplicável':
            require('condicional' in task['Situação'], label, 'Dispensa em item obrigatório')
        if outcome in ('falhou', 'inconclusivo'):
            require(row['Próxima ação'].strip(), label, 'Falta indicar como prosseguir')
        recorded.add(task['ID'])
        totals[env][outcome] += 1
        if latest is not None:
            latest[task['ID']] = max(day, latest.get(task['ID'], ''))
        if groups is not None:
            by_image = groups.setdefault(task['ID'], {})
            group = (env, row['CRC32'].lower())
            by_image.setdefault(group, dict.fromkeys(OUTCOMES, 0))[outcome] += 1
    return totals, [k for k in tasks if k not in recorded]


def write_matrix(rows, groups, dst):
    """Use only the public task list, validated versions and counts. Never infer acceptance."""
    writer = csv.writer(dst, quoting=csv.QUOTE_ALL, lineterminator='\n')
    writer.writerow(['ID', 'Título', 'Situação no backlog', 'Ambiente', 'CRC32', 'Tentativas',
                     *(key.capitalize() for key in OUTCOMES)])
    for task in rows:
        fields = [task['ID'], task['Título'], task['Situação']]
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
    groups = {}
    try:
        if not path.is_file():
            raise ValueError('Arquivo de tentativas inválido')
        with path.open('rb') as src:
            data = src.read(4 * 1024 * 1024 + 1)
        if len(data) > 4 * 1024 * 1024:
            raise ValueError('Arquivo de tentativas maior que 4 MiB')
        totals, missing = check_attempts(rows, StringIO(data.decode('utf-8-sig'), newline=''), groups=groups)
    except (OSError, UnicodeError, csv.Error):
        raise ValueError('Arquivo de tentativas ilegível ou CSV inválido') from None
    if matrix:
        write_matrix(rows, groups, sys.stdout)
        return
    print(f'{len(rows) - len(missing)} de {len(rows)} itens com tentativa registrada')
    for env, counts in totals.items():
        if sum(counts.values()):
            print(env, '·', ' · '.join(f'{key} {count}' for key, count in counts.items()))
    for outcome, label in (('falhou', 'Com falha registrada'), ('inconclusivo', 'Com tentativa inconclusiva')):
        affected = [task['ID'] for task in rows
                    if any(result[outcome] for result in groups.get(task['ID'], {}).values())]
        if affected:
            print(label, '·', ', '.join(affected))
    if missing:
        print('Sem tentativa no arquivo ·', ', '.join(missing))
    print('A conferência preserva o histórico e não altera a situação do backlog.')


def inputs_of(row):
    return row['IDs que fornecem insumos'].split(' | ') if row['IDs que fornecem insumos'] else []


def consumers(rows, key):
    return [row['ID'] for row in rows if key in inputs_of(row)]


def pending_table(rows):
    """Order open work by input depth, then priority and ID. Never infer closure from test counts."""
    tasks = {r['ID']: r for r in rows if r['Situação'].startswith('Aberto')}
    inputs = {k: [p for p in inputs_of(r) if p in tasks] for k, r in tasks.items()}
    depth = {}
    for key in TopologicalSorter(inputs).static_order():
        depth[key] = 1 + max((depth[p] for p in inputs[key]), default=0)
    lines = ['| Order | Item | Priority | Open item | Inputs still open |',
             '| ---: | --- | --- | --- | --- |']
    for key in sorted(tasks, key=lambda k: (depth[k], tasks[k]['Prioridade sugerida'], k)):
        row = tasks[key]
        priority = row['Prioridade sugerida']
        if 'condicional' in row['Situação']:
            priority += ' · conditional'
        links = ', '.join(f'[{p[-2:]}](#{p.lower()})' for p in inputs[key]) or '—'
        lines.append(f"| {depth[key]} | [{key}](#{key.lower()}) | {priority} | {row['Título']} | {links} |")
    return '\n'.join(lines)


def verify_pending(backlog, rows):
    title = '## Open items by dependency order'
    require(backlog.splitlines().count(title) == 1, 'Pendências', 'Seção ausente ou repetida')
    section = backlog.split(title, 1)[1].split('\n## ', 1)[0]
    table = '\n'.join(line for line in section.splitlines() if line.lstrip().startswith('|'))
    require(table == pending_table(rows) and table in section,
            'Pendências', 'Confira a lista gerada com --pendencias')


def show_item(rows, key):
    """Use only the checked public records. A dependency does not imply acceptance."""
    tasks = {row['ID']: row for row in rows}
    require(key in tasks, 'Ficha', 'Use um ID entre GPON-01 e GPON-29')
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
    print(key, '·', task['Título'])
    print(task['Etapa'], '·', task['Prioridade sugerida'], '·', task['Situação'])
    print('Insumos diretos ·', ', '.join(inputs_of(task)) or 'Nenhuma ficha anterior')
    print('Uso direto ·', ', '.join(direct) or 'Nenhum')
    print('Uso indireto ·', ', '.join(indirect) or 'Nenhum')
    for field in ('Recursos ou dados necessários', 'Preparo sem serial', 'Trabalho pendente',
                  'Critério de aceite', 'Evidência a guardar', 'Resultado', 'Referência da evidência'):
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
    # Only check local references. Binary kit members are checked separately
    # by --artefatos, so documentation checks also work without a build.
    anchors = re.findall(r'<a id="([^"]+)"></a>', backlog)
    require(len(anchors) == len(set(anchors)), 'Backlog', 'Âncora repetida')
    headings = {}
    for link in set(re.findall(r'\]\(([^)]+)\)', backlog)):
        path, _, anchor = link.partition('#')
        if not path:
            require(anchor in anchors, 'Backlog', f'Âncora ausente · {link}')
            continue
        if path.startswith(('https://', 'http://')):
            continue
        target = (PLANNING/path).resolve()
        require(target.is_relative_to(ROOT) and target.is_file(), 'Backlog', f'Arquivo ausente · {link}')
        if not anchor:
            continue
        if path == 'ROADMAP.md' and re.fullmatch(r'L[1-9]\d*', anchor):
            line = int(anchor[1:])
            require(line <= len(roadmap) and roadmap[line-1][:6] in ('- [ ] ', '- [x] '),
                    'Backlog', f'Requisito ausente · {link}')
            continue
        if target not in headings:
            titles = re.findall(r'^#+ (.+)$', target.read_text(encoding='utf-8'), re.M)
            headings[target] = {re.sub(r'[^\w -]', '', title.lower()).replace(' ', '-') for title in titles}
        require(anchor in headings[target], 'Backlog', f'Seção ausente · {link}')


def validate(rows, roadmap, backlog):
    check_links(backlog, roadmap)
    phases = list(sections(roadmap))
    blocks = re.findall(r'^### (GPON-\d{2}) · (.*?)(?=\n\n(?:<a id=|## )|\Z)', backlog, re.S | re.M)
    lines = backlog.splitlines()
    groups = [group for line, group in zip(lines, sections(lines)) if line.startswith('### GPON-')]
    ids = [f'GPON-{n:02d}' for n in range(1, 30)]
    require([k for k, _ in blocks] == ids and [r['ID'] for r in rows] == ids and len(groups) == len(ids),
            'Backlog', 'Uma ficha e uma linha por ID, na ordem do roteiro')
    dependencies, reports, sources = {}, {}, set()
    attempts = 0
    for row, (key, block), group in zip(rows, blocks, groups):
        require(None not in row and None not in row.values(), key, 'Linha CSV incompleta')
        match = re.fullmatch(r'ROADMAP\.md#L([1-9]\d*)', row['Origem'])
        require(match and f"[Roadmap, line {match[1]}]({match[0]})" in block, key, 'Origem divergente')
        line = int(match[1])
        require(line <= len(roadmap) and line not in sources, key, 'Linha ausente ou repetida')
        require(group and group == row['Etapa'] == phases[line-1], key, 'Etapa diferente do roteiro')
        sources.add(line)
        task = roadmap[line-1]
        require(task[:6] in ('- [ ] ', '- [x] ') and task[6:] == row['Requisito original'],
                key, 'Requisito diferente do roteiro')
        require(task.startswith('- [ ]') == row['Situação'].startswith('Aberto'),
                key, 'Situação divergente do roteiro')
        body = block.splitlines()
        require(body and body[0] == row['Título'] and
                f'<a id="{key.lower()}"></a>\n\n### {key} · ' in backlog, key, 'Título ou âncora divergente')
        for col, label in (('Evidência atual', ''), ('Preparo sem serial', 'Without serial'),
                           ('Trabalho pendente', 'Still to do'), ('Critério de aceite', 'Acceptance'),
                           ('Evidência a guardar', 'Evidence')):
            prefix = f'- **{label}** — ' if label else ''
            require(row[col] and prefix + row[col] in body, key, col)
        # Links are relative to the backlog; the CSV lists paths from the root.
        local = [os.path.relpath(PLANNING/s, ROOT) for s in re.findall(r'\]\(([^)#]+)\)', block)
                 if not s.startswith(('https://', 'http://'))]
        require(local == row['Fontes locais'].split(' | '), key, 'Fontes divergentes')
        deps = inputs_of(row)
        require(len(deps) == len(set(deps)) and all(dep in ids for dep in deps),
                key, 'Dependência desconhecida ou repetida')
        links = ', '.join(f'[{dep}](#{dep.lower()})' for dep in deps)
        inputs = (links + ' · ' if links else '') + row['Recursos ou dados necessários']
        header = f"**{row['Prioridade sugerida']}** · {row['Tipo']} · **Inputs** — {inputs}"
        require(header in body, key, 'Prioridade, tipo ou insumos divergentes')
        dependencies[key] = deps
        result, ref = row['Resultado'], row['Referência da evidência']
        when = row['Data da última tentativa']
        if not (result or ref or when):
            continue
        require(result and ref and when and date.fromisoformat(when).isoformat() == when,
                key, 'Registro de tentativa incompleto')
        if ref.startswith('docs/reports/REPORT-') or ref.endswith('#coverage-by-item'):
            name, _, section = ref.partition('#')
            require(re.fullmatch(r'docs/reports/REPORT-[a-f0-9]{8}\.md', name)
                    and section == 'coverage-by-item', key, 'Relatório inválido')
            if name not in reports:
                reports[name] = (ROOT/name).read_text(encoding='utf-8').splitlines()
            prefix = f'| [{key}](../planning/BACKLOG.md#{key.lower()}) | '
            require('## Coverage by item' in reports[name] and
                    [line for line in reports[name] if line.startswith(prefix)] == [prefix + result + ' |'],
                    key, 'Evidência diferente do relatório')
        attempts += 1
    require(all(i in sources for i, line in enumerate(roadmap, 1) if line.startswith('- [ ] ')),
            'Roteiro', 'Pendência sem ID')
    TopologicalSorter(dependencies).prepare()
    return attempts


def verify_kit(raw, name, files):
    """Compare all members, including the manifest, without extracting the ZIP."""
    with zipfile.ZipFile(BytesIO(raw)) as kit:
        entries = kit.infolist()
        require(len(entries) == len(files), name, 'Quantidade de arquivos divergente')
        for entry, path in zip(entries, sorted(files)):
            require(entry.orig_filename == f'{name}/{path}' and not entry.flag_bits
                    and entry.compress_type == zipfile.ZIP_DEFLATED
                    and entry.file_size == len(files[path]) and kit.read(entry) == files[path],
                    name, f'Arquivo ausente ou diferente da árvore local · {path}')


# Reports link the image, the kit and the raw records from docs/reports.
ARTIFACTS = '../../openwrt'


def verify_table(lines, artifacts):
    for path, raw in artifacts.items():
        digest = sha256(raw).hexdigest()
        row = f'| [{path}]({ARTIFACTS}/{path}) | {len(raw)} | `{digest}` |'
        require(lines.count(row) == 1, path, 'Tamanho ou SHA-256 não confere com o relatório')


def verify_kernel_notes(lines, digest):
    recorded = re.findall(r'^The kernel notes have SHA-256 `([0-9a-f]{64})`', '\n'.join(lines), re.M)
    require(recorded == [digest], 'Kernel', 'Identificador ausente, duplicado ou diferente da imagem de RAM')


def verify_rows(lines, header, expected):
    label = header.split(' | ')[0]
    starts = [i for i, line in enumerate(lines) if line.startswith(f'| {label} |')]
    require(len(starts) == 1, label, 'Tabela ausente ou repetida')
    pos = starts[0]
    require(lines[pos] == f'| {header} |', label, 'Colunas ou unidades diferentes do ensaio')
    n = len(header.split(' | '))
    require(pos+1 < len(lines) and re.fullmatch(r'\|(?: *:?-{3,}:? *\|){%d}' % n, lines[pos+1]),
            label, 'Cabeçalho incompleto')
    pos += 2
    for i, values in enumerate(expected, 1):
        row = '| ' + ' | '.join(map(str, values)) + ' |'
        require(pos < len(lines) and lines[pos] == row, label, f'Linha {i} diferente do ensaio')
        pos += 1
    require(pos == len(lines) or not lines[pos].lstrip().startswith('|'), label, 'Linha excedente')


def verify_protection_table(lines, traces):
    rows = []
    for name, trial in traces['ensaios'].items():
        intervals = trial['intervalos_us']
        feedback = trial['retorno_energia_us']
        rows.append((f'`{name}`', trial['eventos'], intervals['estabilizacao_min'],
                     intervals['partida_max'], intervals['desligamento_max'], trial['parada_controlador_max_us'],
                     feedback['presente_max'], feedback['ausente_max']))
    verify_rows(lines, 'Fictitious test | Events | Minimum settling in µs | Maximum startup in µs | '
                'Maximum total shutdown in µs | Maximum controller stop in µs | '
                'Maximum time to presence (µs) | Maximum time to absence (µs)', rows)


def verify_inconclusive(backlog, rows, groups):
    """Check the summary against the history and the direct consumers of each input."""
    keys = [row['ID'] for row in rows
            if any(t['inconclusivo'] for t in groups.get(row['ID'], {}).values())]
    overview = backlog.partition('## Index of open items')[0]
    entries = [line.split(' | ') for line in overview.splitlines() if line.startswith('| [GPON-')]
    require(len(entries) == len(keys), 'Histórico', 'Total de itens inconclusivos divergente')
    for key, fields in zip(keys, entries, strict=True):
        links = ', '.join(f'[{k}](#{k.lower()})' for k in consumers(rows, key))
        require(len(fields) == 3 and fields[0] == f'| [{key}](#{key.lower()})' and fields[1].strip()
                and fields[2] == links + ' |', key, 'Item inconclusivo ou uso direto divergente')


def verify_history(lines, rows, src, crc, *, backlog=None):
    groups, latest = {}, {}
    totals, missing = check_attempts(rows, src, image=crc, groups=groups, latest=latest)
    require(not missing, 'Histórico', 'Há itens sem tentativa na rodada de software')
    count = sum(sum(outcomes.values()) for outcomes in totals.values())
    label = f'[history of this round](ATTEMPTS-{crc}.csv) contains {count} records for the {len(rows)} items.'
    require(sum(label in line for line in lines) == 1, 'Histórico', 'Quantidade ou vínculo divergente')
    for task in rows:
        require(latest[task['ID']] == task['Data da última tentativa'],
                task['ID'], 'A data no backlog diverge da tentativa mais recente')
    if backlog is not None:
        label = (f'[RAM history for {crc}](../reports/ATTEMPTS-{crc}.csv) '
                 f'records {count} checks of the {len(rows)} items ')
        require(backlog.count(label) == 1, 'Histórico', 'Versão ou total de tentativas divergente no backlog')
        verify_inconclusive(backlog, rows, groups)
    verify_rows(lines, 'Test environment | Passed | Failed | Inconclusive | Not applicable',
                [(SHOWN.get(env, env), *outcomes.values()) for env, outcomes in totals.items() if sum(outcomes.values())])
    return groups


def verify_qemu_tables(lines, traffic, trials, trace):
    """Check the published numbers, including units and order, against this run."""
    def decimal(value):
        return f'{value:.3f}'

    phases = {'reserva': 'Reservation', 'programacao': 'Programming', 'conferencia': 'Check',
              'publicacao': 'Publication', 'supervisao': 'Supervision', 'parada': 'Stop'}
    verify_rows(lines, 'Stage | RX and TX admission | RX engine | TX engine | Instant on the guest monotonic clock in ns', [
        (phases[row['fase']], 'Open' if row['rx_ativo'] else 'Closed',
         'Idle' if row['rx_ocioso'] else 'Busy', 'Idle' if row['tx_ocioso'] else 'Busy', row['ns'])
        for row in trace['leituras']
    ])
    rounds = traffic['rodadas']
    verify_rows(lines, 'Round | Interface | Session / generation | DNS | Echo p50 in ms | Echo p95 in ms | '
          'Simultaneous UDP per direction in Mbit/s | Simultaneous TCP per direction in Mbit/s', [
        (r['rodada'], f"`{r['interface']}`", f"{r['sessao']['epoch']} / {r['sessao']['generation']}",
         r['consultas_dns'], decimal(r['udp']['p50_ns']/1e6), decimal(r['udp']['p95_ns']/1e6),
         decimal(r['udp_duplex']['mbps_por_sentido']), decimal(r['tcp_duplex']['mbps_por_sentido']))
        for r in rounds
    ])
    outages, messages = [], []
    for fault, trial in zip(traffic['falhas'], trials, strict=True):
        label = SHOWN[fault['motivo']]
        before, after = fault['de'], fault['para']
        require(fault['motivo'] == trial['motivo'] and 1 <= before < after <= len(rounds),
                label, 'Falha diferente da série de recuperações')
        start, end = rounds[before-1]['sessao'], rounds[after-1]['sessao']
        outages.append((label, f'{before} → {after}', f"{start['epoch']} → {end['epoch']}",
                        f"{start['generation']} → {end['generation']}",
                        decimal(fault['fechamento_ns']/1e6), decimal(fault['retomada_ns']/1e9)))
        counts = trial['gerenciamento']
        messages.append((label, counts['ate_falha']['rx'], counts['ate_falha']['tx'],
                         counts['retomada']['rx'], counts['retomada']['tx']))
    verify_rows(lines, 'Simulated failure | Rounds | Session | Generation | Closing in ms | Resumption in s', outages)
    verify_rows(lines, 'Failure | Requests up to the failure | Responses completed up to the failure | '
          'Requests in the resumption | Responses in the resumption', messages)


def olt_checker():
    saved = sys.path.copy()
    try:
        sys.path.insert(0, str(ROOT/'openwrt/gpon'))
        import olt_profile
        return olt_profile
    finally:
        sys.path[:] = saved


def verify_queue_window(trace, binding, paths):
    olt_checker().queue_profile.verify_queue_window(trace, binding, paths)


def verify_olt_template(raw, crc):
    checker = olt_checker()
    empty = json.loads(raw, object_pairs_hook=checker.offline.unique)
    missing, issues = checker.inspect_plan(empty, crc)
    require(not issues and len(missing) == 2 + sum(map(len, checker.RULES.values())),
            'OLT', 'O modelo público precisa estar sem informações de bancada')
    return len(missing)


def verify_gem_record(lines, crc, example, scheduler, record, traffic, series, intervals):
    checker = olt_checker()

    def decode(raw):
        return json.loads(raw, object_pairs_hook=checker.offline.unique)

    table = decode(scheduler)
    plan = decode(example)
    result = checker.check_intervals(plan, crc, table, decode(intervals))
    require(result['origem'] == 'simulacao' and not result['ensaio_fisico'] and
            not result['ausentes'] and not result['divergencias'] and
            [(r['evento'], r['sessao']['generation'], r['rota']) for r in result['intervalos']] ==
            [('inicial', 9, 2), ('reconfiguracao', 10, 2), ('novo_registro', 11, 2)],
            'GEM', 'Série de exemplo sem reconfiguração e novo registro coerentes')
    route = checker.gem_history.guest_route(crc, table=table, plan=plan)
    samples = checker.gem_history.verify(record, crc, traffic, series, route)
    names = ('Power', 'Isolation', 'Supervision')
    verify_rows(lines, 'GEM resumption | Session | Revision | Generation | First read in ns | '
                'Second read in ns | Total duration in ns',
                [(cause, m['epoch'], m['revision'], m['generation'], m['first'], m['last'],
                  m['end'] - m['start']) for cause, m in zip(names, samples, strict=True)])


def verify_olt_record(lines, crc, blank, example, scheduler, files, series):
    checker = olt_checker()
    count = verify_olt_template(blank, crc)

    def decode(raw):
        return json.loads(raw, object_pairs_hook=checker.offline.unique)

    def sample(name):
        return files['openwrt/gpon/exemplo-' + name]

    result = checker.check(decode(example), crc, omci=decode(sample('perfil-omci.json')),
                           scheduler=decode(scheduler), olt=decode(sample('olt.json')), onu=sample('onu.txt'),
                           queues=decode(sample('filas.json')), wan=sample('wan.txt'),
                           traffic=sample('trafego.json'), series=series)
    require(result['origem'] == 'simulacao' and result['etapa'] == 'trafego_virtual'
            and result['autenticacao_adicional'] is True and not result['ensaio_fisico']
            and not result['ausentes'] and not result['divergencias'],
            'OLT', 'Perfil simulado incompatível com a sequência, as filas ou o tráfego')
    flow, route, omci = result['trafego'], result['selecao'], result['omci']
    require(len(omci['leituras_mib']) == 1, 'OLT', 'Leitura da MIB ausente ou repetida')
    upload = omci['leituras_mib'][0]
    verify_rows(lines, 'Simulated OLT profile | Result', [
        ('Blank fields in the template', count), ('OMCI requests in the plan', omci['pedidos']),
        ('Rows read and available in the MIB', f"{upload['lidas']} of {upload['linhas']}"),
        ('Expected and observed route', f"{route['rota']} and {result['rota_observada']}"),
        ('T-CONT position', route['slot']), ('Simulated upstream physical queue', route['fila_fisica_us']),
        ('Downstream selector', route['seletor_ds']), ('Generation', result['geracao']),
        ('DHCPv4 round', flow['rodada']), ('DNS queries', flow['consultas_dns']),
        ('IPv4 MTU in bytes', flow['mtu_ip']),
        ('UDP echoes lost and sent', f"{flow['perdidos']} of {flow['enviados']}"),
        ('RTT p95 in ns', flow['rtt_p95_ns']), ('TCP bytes per direction', flow['bytes_tcp_por_sentido']),
        ('Upstream in ns', flow['subida_ns']), ('Downstream in ns', flow['descida_ns']),
    ])


def verify_gmac_record(lines, raw, crc, *, gate=False, owner=False, integrated=False, registration=False,
                       feedback=False, tx=False, stop=False):
    sys.path.insert(0, str(ROOT/'openwrt/gpon'))
    try:
        from gmac_history import read_export
    finally:
        sys.path.pop(0)
    tx = tx or stop
    feedback = feedback or tx
    registration = registration or feedback
    integrated = integrated or registration
    record = read_export(raw, crc, gate=gate, owner=owner, integrated=integrated,
                         registration=registration, feedback=feedback, tx=tx, stop=stop)
    irq, fences, ring = record[:3]
    title = 'Virtual GMAC counter'
    metrics = [
        ('IRQ enables', irq[0]), ('IRQ blocks', irq[1]),
        ('ISR1 reads', irq[2]), ('Selective acknowledgments', irq[3]),
        ('Acknowledgments with LAN pending', irq[4]), ('Events serviced by the LAN', irq[5]),
        ('Confirmed stops', fences), ('Writes to the second ring', ring[0]),
        ('Base writes', ring[1]), ('Complete configuration reads', ring[2]),
    ]
    if gate or owner or integrated:
        title = 'Counter with second-ring admission'
        opens, injected, closes = record[3]
        metrics.extend([('Openings by the adapter', opens), ('Flows already open in the test', injected),
                        ('Closings by the adapter', closes)])
    if owner or integrated:
        title = 'Counter with GMAC binding'
        metrics.extend(zip(('Rejected bindings', 'Retentions due to binding mismatch',
                            'Openings rejected before the command', 'Conflicts between controllers',
                            'New bindings after release'), record[4], strict=True))
    if integrated:
        title = 'Counter with binding of RX2 to the status client'
        metrics.extend(zip(('Receive configurations rejected', 'Calls from another controller',
                            'Calls after release', 'Joint bindings rejected',
                            'Direct bindings completed', 'Late interrupts acknowledged',
                            'LAN events preserved', 'Improper acknowledgments rejected',
                            'I²C reservations rejected', 'I²C address conflicts',
                            'I²C reservations released', 'I²C bindings completed',
                            'Failures in the preliminary client check', 'Client removals blocked',
                            'Memory swaps on binding', 'Memory swaps on release'),
                           record[5], strict=True))
    if registration:
        title = 'GMAC after IRQ reopening'
        requests = 'GMAC registrations until the first interface stop' if stop else 'GMAC registrations on the IRQ'
        metrics.extend(zip((requests, 'Registrations of another handler rejected',
                            'Operations with the previous registration rejected', 'First sequence',
                            'Sequence after reopening'), record[6], strict=True))
    if feedback:
        title = 'GMAC with independent reading of RX2'
        metrics.extend(zip(('Bindings rejected due to read failure', 'Releases retained due to read failure',
                            'Engine state reads', 'Buffer format reads',
                            'Samples with admission open', 'Samples with engine busy'), record[7], strict=True))
    if tx:
        title = 'GMAC with TX feedback by SID'
        metrics.extend(zip(('Bindings rejected on the initial TX read', 'Mismatched TX controls rejected',
                            'Overlaps with the RX2 feedback rejected', 'Releases retained due to TX failure',
                            'TX read failures in service', 'TX reads by SID',
                            'Samples with TX open', 'Samples with TX busy',
                            'Openings confirmed on the OMCC TX', 'Closings confirmed on the OMCC TX'),
                           record[8], strict=True))
    if stop:
        title = 'GMAC with RX2 release before IRQ removal'
        metrics.extend(zip(('Releases rejected with active service', 'Retentions before the last stop',
                            'Reservations released with the IRQ registered', 'Interface stops by the kernel',
                            'Reopenings with a new reservation', 'Sequence after the last stop'),
                           record[9], strict=True))
    verify_rows(lines, title + ' | Total', metrics)


def verify_scheduler_record(lines, raw, crc, *, sid_gate=False, data=False, drain=False):
    sys.path.insert(0, str(ROOT/'openwrt/gpon'))
    try:
        from scheduler_history import read_export
    finally:
        sys.path.pop(0)
    report = read_export(raw, crc, sid_gate=sid_gate, data=data, drain=drain)
    progress, totals = report[:2]
    verify_rows(lines, 'Active generation | Cumulative installations | Reservations returned', progress)
    verify_rows(lines, 'Writes to the selectors and to admission | TX openings | TX closings | Returns',
                [totals])
    if sid_gate or data or drain:
        sid, engine = report[2:4]
        labels = (
            'Configurations rejected before the reservation',
            'Queue conflicts rejected',
            'Openings in the SID selector',
            'Closings in the SID selector',
            'Data commands with the management SID active',
            'Data commands with the management SID inactive',
            'Data commands with no effect',
            'TX control rejections',
            'TX control interrupts',
            'Failures with TX active',
            'Reservations held until confirmation',
            'Openings confirmed by the engine',
            'Closings confirmed by the engine',
        )
        verify_rows(lines, 'Management SID control | Total', list(zip(labels, sid + engine, strict=True)))
    if data or drain:
        owner, samples = report[4:6]
        labels = (
            'Scheduler profiles rejected', 'Requests with old binding rejected',
            'Contention rejections', 'Reservations interrupted before the write',
            'Reservations obtained', 'Reservations returned', 'Services with GEM read',
            'Engine read profiles rejected', 'Failures in the queue query',
            'Failures in the GEM query', 'Cycles with RX and TX observed',
            'States rejected after stop', 'Idle states confirmed',
            'States accepted with the service active', 'States rejected due to loss of admission',
        )
        verify_rows(lines, 'Data engine feedback | Total', list(zip(labels, owner + samples, strict=True)))
    if drain:
        labels = (
            'Profiles with invalid deadlines rejected', 'Stops with waiting',
            'Reads with RX or TX busy', 'Reads with both idle',
            'Wait intervals', 'Returns to activity after idle',
        )
        verify_rows(lines, 'Data queue stop | Total', list(zip(labels, report[6], strict=True)))


def verify_omci_record(lines, raw, crc):
    base = ROOT/'openwrt'
    sys.path[:0] = [str(base), str(base/'gpon')]
    try:
        from omci_history import verify
    finally:
        del sys.path[:2]
    verify(raw, crc)
    rows = list(csv.DictReader(StringIO(raw.decode('ascii')), strict=True))
    results = []
    for start, end in ((1, 11), (12, 17), (18, 21), (22, 25), (26, 37), (38, 40), (41, 42)):
        chunk = rows[start-1:end]
        final = chunk[-1]
        results.append((f'{start}–{end}', final['revisao'], final['sincronismo_mib'],
                        final['rx'], final['tx'], max(int(r['primeira_us']) for r in chunk),
                        max(int(r['repeticao_us']) for r in chunk)))
    verify_rows(lines, 'OMCI requests | Revision | MIB sync | RX | TX | Max. initial in µs | Max. repetition in µs',
                results)


def verify_descriptor_record(lines, raw, crc, epoch):
    base = ROOT/'openwrt'
    sys.path[:0] = [str(base), str(base/'gpon')]
    try:
        from descriptor_history import verify
        from offline import unique
    finally:
        del sys.path[:2]
    data = json.loads(raw, object_pairs_hook=unique)
    verify(data, crc, epoch)
    results = []
    for direction in ('rx', 'tx'):
        for fmt in ('basico', 'estendido'):
            samples = [s for s in data['amostras'] if s['sentido'] == direction and s['formato'] == fmt]
            results.append((direction.upper(), 'Basic' if fmt == 'basico' else 'Extended',
                            len(samples), sum(s['bytes_omci'] for s in samples),
                            samples[0]['indice'], samples[-1]['indice'],
                            sum(s['indice'] == data[direction]['posicoes'] - 1 for s in samples)))
    verify_rows(lines, 'OMCI ring | Format | Samples | OMCI bytes | First index | Last index | Ring wraps',
                results)


def verify_wiring_template(lines, crc, raw, tree):
    base = ROOT/'openwrt'
    sys.path[:0] = [str(base), str(base/'gpon')]
    try:
        import wiring
        from offline import unique
    finally:
        del sys.path[:2]
    data = json.loads(raw, object_pairs_hook=unique)
    require(data == wiring.empty(crc), 'Mapa', 'O modelo público precisa estar sem observações')
    report = wiring.check(data, crc, tree)
    sw = report['software']
    require(report['pendente'] and not report['ensaio_fisico'] and not sw['mestres_i2c_ativos'],
            'Mapa', 'Modelo ou imagem passiva incompatível')
    results = []
    for pin in sw['reservas_dtb']:
        groups = [name for name, pins in sw['grupos'].items() if pin in pins]
        uses = [name for name, n in sw['parametros_script'].items() if pin == n]
        results.append((pin, ', '.join(groups) or '—', ', '.join(uses) or '—'))
    verify_rows(lines, 'Reserved pin | Groups consulted | Script parameter', results)


def verify_signal_record(lines, crc, raw, traffic, series, onu, meter, blank, instrument):
    base = ROOT/'openwrt'
    sys.path[:0] = [str(base), str(base/'gpon')]
    try:
        import optical_series
        import signal_history
        from offline import unique
    finally:
        del sys.path[:2]
    timing = signal_history.verify(raw, crc, traffic=traffic, series=series)
    require(json.loads(blank, object_pairs_hook=unique) == optical_series.blank_instrument(),
            'Instrumento', 'O modelo público precisa estar sem dados de bancada')
    spec = json.loads(instrument, object_pairs_hook=unique)
    require(type(spec) is dict, 'Instrumento', 'Ficha simulada ausente')
    pair = optical_series.check(json.loads(onu, object_pairs_hook=unique),
                                json.loads(meter, object_pairs_hook=unique), crc, trace=raw, instrument=spec)
    require(not pair['pendencias'] and pair['leituras'] == {'antes': 2, 'depois': 2},
            'Signal', 'Série de potência simulada divergente')
    verify_rows(lines, 'QEMU interval | Duration in ns', [
        ('LOS to selective acknowledgment', timing['reconhecimento_ns']),
        ('LOS to inhibit', timing['inibicao_ns']),
        ('LOS to cutoff', timing['corte_ns']),
        ('LOS to stop', timing['parada_ns']),
        ('O2 to O5', timing['ativacao_ns']),
        ('O5 to service', timing['servico_ns']),
        ('Start of interruption to network ready', timing['rede_ns']),
    ])
    verify_rows(lines, 'Simulated pair | Phase | Maximum RX error in dB | Maximum TX error in dB', [
        (p['ordem'], SHOWN[p['fase']], p['rx_erro_max_db'], p['tx_erro_max_db']) for p in pair['pares']
    ])
    verify_rows(lines, 'Fictitious meter | Range margin in dB | Shortest guaranteed window in ns | '
                'Declared minimum in ns | Time margin in ns', [
        (direction.upper(), row['margem_faixa_db'], row['menor_janela_ns'], row['janela_min_ns'],
         row['margem_janela_ns']) for direction, row in pair['instrumento'].items()
    ])


def verify_tcp_record(lines, crc, stats, traffic, series, measurements):
    base = ROOT / 'openwrt'
    sys.path[:0] = [str(base), str(base/'gpon')]
    try:
        import endpoint_history
    finally:
        del sys.path[:2]
    tcp = []
    endpoint_history.read_export(stats, crc, traffic, series, tcp=tcp)
    require(len(tcp) == 44, 'TCP', 'Faltam as duas fases e os dois sentidos das 11 rodadas')
    stream = StringIO()
    writer = csv.DictWriter(stream, tuple(tcp[0]), lineterminator='\n')
    writer.writeheader()
    writer.writerows(tcp)
    require(stream.getvalue().encode('ascii') == measurements, 'TCP', 'Medições incompatíveis com o registro v5')
    expected = []
    for phase, label in (('sequencial', 'Sequential'), ('simultanea', 'Simultaneous')):
        for direction in ('subida', 'descida'):
            group = [r for r in tcp if r['fase'] == phase and r['sentido'] == direction]
            require([r['rodada'] for r in group] == list(range(1, 12)), 'TCP', 'Rodada fora de ordem')
            totals = [sum(r[k] for r in group) for k in ('bytes_uteis', 'bytes_retransmitidos',
                      'segmentos_dados', 'segmentos_sem_dados', 'duracao_carga_ns')]
            expected.append((label, SHOWN[direction], *totals, totals[0] * 8_000_000 // totals[-1]))
    verify_rows(lines, 'TCP mode | Direction | Payload bytes | Repeated bytes | Segments with data | '
                'Segments without data | Load time in ns | Goodput in kbit/s', expected)


def verify_management_record(lines, crc, stats, traffic, series):
    base = ROOT / 'openwrt'
    sys.path[:0] = [str(base), str(base/'gpon')]
    try:
        import endpoint_history
    finally:
        del sys.path[:2]
    exchanges = []
    endpoint_history.read_export(stats, crc, traffic, series, management=exchanges)
    require(len(exchanges) == 12, 'HTTPS', 'Faltam as 12 consultas pela LAN virtual')
    expected = []
    for cause, label in (('signal', 'Signal'), ('supply', 'Power'),
                         ('isolation', 'Isolation'), ('watchdog', 'Supervision')):
        group = [(phase, ns) for fault, phase, ns in exchanges if fault == cause]
        require([phase for phase, _ in group] == ['antes', 'durante', 'depois'],
                'HTTPS', 'Fase da consulta pela LAN fora de ordem')
        expected.append((label, *(ns for _, ns in group)))
    verify_rows(lines, 'Service failure | Before in ns | During in ns | After in ns', expected)


def check_endpoints(stats, traffic, series):
    """Read one QEMU run. Never consult host or board interface counters."""
    base = ROOT / 'openwrt'
    sys.path[:0] = [str(base), str(base/'gpon')]
    try:
        import offline
        import endpoint_history
        crc = offline.report()['crc32']
    finally:
        del sys.path[:2]
    raw = offline.read_local(stats)
    tcp = []
    totals = endpoint_history.read_export(raw, crc, offline.read_local(traffic),
                                          offline.read_local(series), tcp=tcp)
    print(f'QEMU · RAM {crc} · {len(totals)} rodadas com as duas interfaces e o DMA conferidos')
    version = int(raw.split(b' ', 1)[0].removeprefix(b'endpoints=v'))
    if version >= 2:
        print('Rotas IPv4 · 14 consultas DNS, 4 retiradas e 10 rotas alternativas recusadas')
        if version >= 3:
            print('Recepção compartilhada · 4 quadros antigos descartados e 8 da LAN encaminhados pelo anel')
        if version >= 4:
            print('LAN virtual · 12 trocas UDP antes, durante e após as falhas, 96 datagramas por sentido')
        if version >= 6:
            print('HTTPS · 12 páginas estáticas conferidas por nome na LAN virtual, 24 quadros aceitos e 96 recusados no teste do filtro')
    else:
        print('Registro v1 · sem observações da tabela de rotas')
    if tcp:
        for direction in ('subida', 'descida'):
            samples = [row for row in tcp if row['sentido'] == direction]
            print(f"TCP de {direction} · {sum(r['bytes_uteis'] for r in samples)} bytes úteis, "
                  f"{sum(r['bytes_retransmitidos'] for r in samples)} bytes retransmitidos, "
                  f"{sum(r['segmentos_sem_dados'] for r in samples)} segmentos sem dados")
    else:
        print('Registro anterior ao v5 · sem comparação de contadores TCP')
    for i, (up, down) in enumerate(totals, 1):
        print(f'Rodada {i:02d} · {up} pacotes de subida · {down} de descida · sem novos erros ou descartes')


def verify_wifi_record(lines, raw, crc):
    sys.path.insert(0, str(ROOT/'openwrt'))
    try:
        from wifi_record import parse
    finally:
        sys.path.pop(0)
    result = parse(raw, crc)
    require(result['origem'] == 'simulacao' and not result['ensaio_fisico'] and
            [r['modo'] for r in result['ensaios']] == ['ap', 'wds'],
            'Wi-Fi', 'O exemplo precisa conter os dois modos simulados')
    names = {'inicial': 'Initial', 'apos_enlace': 'After the link', 'apos_ap': 'After the AP'}
    rows = []
    for run in result['ensaios']:
        for phase in run['fases']:
            rows.append((run['modo'].upper(), names[phase['fase']], run['limite_retomada_ms'],
                         phase.get('interrupcao_ms', '—'), phase.get('retomada_ms', '—'),
                         phase['subida']['recebidos'], phase['subida']['perdidos'],
                         phase['descida']['recebidos'], phase['descida']['perdidos']))
    verify_rows(lines, 'Fictitious Wi-Fi | Phase | Limit (ms) | Interruption (ms) | Resumption (ms) | '
                'Received upstream | Lost upstream | Received downstream | Lost downstream', rows)


def check_artifacts(backlog, rows):
    from bench_kit import kit_files
    base = ROOT / 'openwrt'
    sys.path.insert(0, str(base))
    try:
        import offline
        image = offline.report()
    finally:
        sys.path.pop(0)
    crc = image['crc32']
    report = f'REPORT-{crc}.md'
    require(f'(../reports/{report})' in backlog, report, 'A RAM atual não consta no backlog')
    lines = (REPORTS/report).read_text(encoding='utf-8').splitlines()
    verify_kernel_notes(lines, image['kernel_notes_sha256'])
    with (REPORTS/f'ATTEMPTS-{crc}.csv').open(encoding='utf-8', newline='') as src:
        groups = verify_history(lines, rows, src, crc, backlog=backlog)
    matrix = StringIO()
    write_matrix(rows, groups, matrix)
    require((REPORTS/f'MATRIX-{crc}.csv').read_bytes() == matrix.getvalue().encode('utf-8'),
            'Histórico', 'Matriz por item, ambiente ou versão divergente')
    name, files = kit_files()
    require(name == f'UF-WIFI-RAM-{crc}', name, 'A imagem mudou durante a conferência')
    samples = 'openwrt/gpon/exemplo-amostras.json'
    idle, issues = offline.idle_readings(json.loads(files[samples], object_pairs_hook=offline.unique),
                                        crc, image['kernel_notes_sha256'])
    require(not issues and idle['origem'] == 'simulacao' and idle['luci_informado'],
            samples, 'Leituras, kernel ou LuCI divergentes no exemplo simulado')
    matrix = 'openwrt/gpon/exemplo-lan.json'
    lan, issues = offline.check_lan(json.loads(files[matrix], object_pairs_hook=offline.unique), crc)
    require(not issues and lan['origem'] == 'simulacao' and len(lan['portas']) == 4,
            matrix, 'Matriz de LAN simulada ausente ou divergente')
    kit = (base/f'{name}.zip').read_bytes()
    recoveries = f'QEMU-{crc}.zip'
    series = offline.read_local(base/recoveries)
    traffic = files['openwrt/gpon/exemplo-trafego.json']
    queues = files['openwrt/gpon/exemplo-filas.json']
    descriptors = files['openwrt/gpon/exemplo-descritores.json']
    protection = files['openwrt/gpon/exemplo-protecao.json']
    gmac = f'GMAC-{crc}.txt'
    record = offline.read_local(base/gmac)
    verify_gmac_record(lines, record, crc)
    gate = f'GMAC-ADMISSAO-{crc}.txt'
    admission = offline.read_local(base/gate)
    verify_gmac_record(lines, admission, crc, gate=True)
    owner = f'GMAC-RX2-{crc}.txt'
    bound = offline.read_local(base/owner)
    verify_gmac_record(lines, bound, crc, owner=True)
    integrated = f'GMAC-OMCC-{crc}.txt'
    joint = offline.read_local(base/integrated)
    verify_gmac_record(lines, joint, crc, integrated=True)
    registration = f'GMAC-IRQ-{crc}.txt'
    reopened = offline.read_local(base/registration)
    verify_gmac_record(lines, reopened, crc, registration=True)
    feedback = f'GMAC-RETORNO-{crc}.txt'
    observed = offline.read_local(base/feedback)
    verify_gmac_record(lines, observed, crc, feedback=True)
    tx_file = f'GMAC-TX-{crc}.txt'
    tx_record = offline.read_local(base/tx_file)
    verify_gmac_record(lines, tx_record, crc, tx=True)
    stop_file = f'GMAC-PARADA-{crc}.txt'
    stop_record = offline.read_local(base/stop_file)
    verify_gmac_record(lines, stop_record, crc, stop=True)
    scheduler = f'AGENDADOR-{crc}.txt'
    registers = offline.read_local(base/scheduler)
    verify_scheduler_record(lines, registers, crc)
    sid_file = f'AGENDADOR-OMCC-{crc}.txt'
    sid_record = offline.read_local(base/sid_file)
    verify_scheduler_record(lines, sid_record, crc, sid_gate=True)
    data_file = f'AGENDADOR-DADOS-{crc}.txt'
    data_record = offline.read_local(base/data_file)
    verify_scheduler_record(lines, data_record, crc, data=True)
    drain_file = f'AGENDADOR-PARADA-{crc}.txt'
    drain_record = offline.read_local(base/drain_file)
    verify_scheduler_record(lines, drain_record, crc, drain=True)
    omci = f'OMCI-{crc}.csv'
    exchanges = offline.read_local(base/omci)
    verify_omci_record(lines, exchanges, crc)
    controls = f'DESCRITORES-{crc}.json'
    words = offline.read_local(base/controls)
    epoch = int(next(csv.DictReader(StringIO(exchanges.decode('ascii'))))['epoch'])
    verify_descriptor_record(lines, words, crc, epoch)
    signal_files = (f'SINAL-{crc}.json', f'SINAL-TRAFEGO-{crc}.json', f'SINAL-RETOMADAS-{crc}.zip',
                    'gpon/exemplo-serie-onu.json', 'gpon/exemplo-serie-medidor.json',
                    'gpon/instrumento.json', 'gpon/exemplo-instrumento.json')
    signal = {path: offline.read_local(base/path) for path in signal_files}
    verify_signal_record(lines, crc, *signal.values())
    wiring_file = 'gpon/mapa-transceptor.json'
    template = offline.read_local(base/wiring_file)
    verify_wiring_template(lines, crc, template, files['openwrt/UF-WIFI.dtb'])
    olt_files = ('gpon/perfil-olt.json', 'gpon/exemplo-perfil-olt.json', 'gpon/vm/queue-profile.json')
    olt = {path: offline.read_local(base/path) for path in olt_files}
    verify_olt_record(lines, crc, *olt.values(), files, series)
    gem_files = (f'GEM-{crc}.json', f'GEM-TRAFEGO-{crc}.json', f'GEM-RETOMADAS-{crc}.zip',
                 'gpon/exemplo-serie-servico.json')
    gem = {path: offline.read_local(base/path) for path in gem_files}
    verify_gem_record(lines, crc, olt[olt_files[1]], olt[olt_files[2]], *gem.values())
    tcp_files = (f'TCP-PONTAS-{crc}.txt', f'TCP-TRAFEGO-{crc}.json', f'TCP-RETOMADAS-{crc}.zip',
                 f'TCP-MEDICOES-{crc}.csv')
    tcp = {path: offline.read_local(base/path) for path in tcp_files}
    verify_tcp_record(lines, crc, *tcp.values())
    web_files = (f'HTTPS-PONTAS-{crc}.txt', f'HTTPS-TRAFEGO-{crc}.json', f'HTTPS-RETOMADAS-{crc}.zip')
    web = {path: offline.read_local(base/path) for path in web_files}
    verify_management_record(lines, crc, *web.values())
    wifi_file = 'gpon/exemplo-wifi.json'
    wifi = offline.read_local(base/wifi_file)
    verify_wifi_record(lines, wifi, crc)
    artifacts = {
        'UF-WIFI-RAM.uImage': files['openwrt/UF-WIFI-RAM.uImage'],
        'UF-WIFI.dtb': files['openwrt/UF-WIFI.dtb'],
        f'{name}.zip': kit, recoveries: series, 'gpon/exemplo-trafego.json': traffic,
        'gpon/exemplo-protecao.json': protection,
        'gpon/exemplo-filas.json': queues,
        'gpon/exemplo-descritores.json': descriptors,
        gmac: record, gate: admission, owner: bound, integrated: joint, scheduler: registers, omci: exchanges,
        sid_file: sid_record, tx_file: tx_record, data_file: data_record,
        drain_file: drain_record, wifi_file: wifi, stop_file: stop_record,
        controls: words, wiring_file: template, registration: reopened, feedback: observed, **signal, **olt, **gem, **tcp, **web,
    }
    verify_table(lines, artifacts)
    verify_kit(kit, name, files)
    trials, issues = offline.qemu_series(series, crc)
    require(not issues and len(trials) == 4, recoveries, 'Série de recuperações divergente')
    summary, issues = offline.compare_traffic(traffic, crc, series)
    require(not issues and summary['serie_conferida'] and len(summary['rodadas']) == 11
            and len(summary['falhas']) == 4 and summary['consultas_dns'] == 14,
            recoveries, 'Medições de tráfego divergentes da série')
    trace = json.loads(queues, object_pairs_hook=offline.unique)
    onu = files['openwrt/gpon/exemplo-onu.txt']
    _, issues = offline.compare_capture(files['openwrt/gpon/exemplo-olt.json'], onu)
    result, errors = offline.check_queues(trace, crc, *offline.parse_binding(onu))
    require(not issues and not errors and result == dict(origem='simulacao', rotas=3, rota=2,
            leituras=6, supervisoes=1, ciclo_conferido=True, drenagem_conferida=True),
            'Filas', 'Ciclo de reserva ou drenagem divergente')
    controls, issues = offline.check_descriptors(json.loads(descriptors, object_pairs_hook=offline.unique),
                                                 crc, offline.parse_binding(onu), trace)
    require(not issues and controls['origem'] == 'simulacao' and controls['amostras'] == 4
            and controls['leituras_rx'] == 2 and controls['vinculo_incluido'] and controls['filas_incluidas']
            and controls['por_sentido'] == {d: {'basico': 1, 'estendido': 1} for d in ('rx', 'tx')},
            'GMAC', 'Exemplo de descritores OMCI divergente do vínculo ou das filas')
    verify_qemu_tables(lines, summary, trials, trace)
    sequence = 'openwrt/gpon/exemplo-sequencia-omci.json'
    plan, issues = offline.check_sequence(json.loads(files[sequence], object_pairs_hook=offline.unique))
    require(not issues and len(plan['sequencia']) == 42
            and [(u['formato'], u['linhas'], u['lidas']) for u in plan['leituras_mib']]
            == [('basico', 10, 10), ('estendido', 11, 11)]
            and plan['sequencia'][-2]['operacao'] == 'mib_reset'
            and not plan['sequencia'][-1]['classes_dinamicas'], sequence, 'Sequência OMCI divergente')
    traces, issues = offline.check_protection(json.loads(protection, object_pairs_hook=offline.unique),
                                              crc, offline._guard)
    require(not issues and traces['origem'] == 'simulacao' and traces['formato'] == 'v3' and
            [t['eventos'] for t in traces['ensaios'].values()] == [9, 11, 9, 9, 10, 12, 13],
            'Proteção', 'Exemplo de proteção divergente')
    verify_protection_table(lines, traces)
    print(f'RAM {crc} · {len(artifacts)} hashes e tamanhos · {len(files)} arquivos do kit · {len(trials)} recuperações do QEMU')
    print('Agendador no QEMU · quatro gerações, escrita, admissão TX, devolução, retorno dos motores e parada das filas conferidos')
    print('Gerenciamento no QEMU · comandos do SID, retorno do motor e isolamento com os dados conferidos')
    print('OMCI no QEMU · 42 pedidos, 42 repetições, oito alterações e sete intervalos conferidos')
    print('Descritores no QEMU · 84 RX e 84 TX em ordem, nos formatos básico e estendido')
    print('Sinal no QEMU · 13 eventos e cinco superquadros conferidos com a recuperação e quatro pares simulados')
    print('Medidor fictício · modelo vazio, validade, faixas e janelas dos dois sentidos conferidos')
    print('Transceptor · sete reservas do DTB e modelo sem dados físicos conferidos')
    print('GMAC no QEMU · vínculo, I²C, admissão, IRQ, RX2, TX por SID, parada e reabertura conferidos nos oito registros')
    print('GMAC simulado · quatro descritores OMCI e duas leituras RX conferidos com o vínculo e as filas')
    print('Filas no QEMU · seis leituras da segunda rota, drenagem de RX e TX e três rodadas de tráfego')
    print('Perfil simulado da OLT · modelo vazio, plano OMCI, seletores e metas da concessão conferidos')
    print('GEM · três leituras do QEMU cruzadas com a retomada do tráfego e série fictícia de serviço conferida')
    print('TCP · 44 medições em duas fases e dois sentidos comparadas aos contadores dos sockets e do DMA')
    print('LAN virtual · filtro IPv4 e ARP e 12 respostas HTTPS conferidas nas quatro falhas')
    print('Identificador do kernel · relatório, três amostras simuladas e LuCI conferidos')
    print('Matriz LAN simulada · quatro conectores e 16 medições de vazão e perda')
    print('Wi-Fi fictício · seis fases de AP e WDS com DHCP, tráfego e tempos conferidos')
    requests = sum(t['gerenciamento']['retomada']['rx'] for t in trials)
    replies = sum(t['gerenciamento']['retomada']['tx'] for t in trials)
    print(f'Gerenciamento no QEMU · {requests} pedidos e {replies} respostas nas quatro retomadas')
    print('Exemplo de proteção · 73 eventos e duas confirmações de corte por ensaio simulado')
    print('Tráfego virtual · 11 rodadas e 14 consultas DNS conferidas com o ZIP da mesma execução')
    print('Relatório · histórico, tempos de proteção, filas, tráfego, interrupções e contadores OMCI conferidos')
    print('Exemplo OMCI · 42 pedidos em ordem e duas leituras completas da MIB')


def main():
    parser = argparse.ArgumentParser(description='Conferir o backlog e as evidências locais.')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--item', metavar='GPON-NN', type=str.upper,
                      help='Consultar o preparo, o aceite, os insumos e as fichas que usam o resultado')
    mode.add_argument('--pendencias', action='store_true',
                      help='Gerar a tabela Markdown de itens abertos por ordem de dependência')
    mode.add_argument('--artefatos', action='store_true',
                      help='Conferir também a imagem, o DTB, o kit e a série do QEMU desta versão')
    mode.add_argument('--pontas-qemu', type=Path, nargs=3, metavar=('CONTADORES', 'TRÁFEGO', 'ZIP'),
                      help='Conferir os pacotes nas duas pontas da mesma execução virtual e comparar com o DMA')
    mode.add_argument('--modelo-tentativas', action='store_true',
                      help='Imprimir um modelo CSV sem resultados, com uma linha por critério')
    mode.add_argument('--tentativas', type=Path, metavar='CSV',
                      help='Conferir registros locais e resumir por ambiente sem imprimir as observações')
    mode.add_argument('--matriz-tentativas', type=Path, metavar='CSV',
                      help='Gerar CSV por item, ambiente e versão, preservando falhas e itens sem tentativa')
    args = parser.parse_args()
    with (PLANNING/'BACKLOG.csv').open(encoding='utf-8', newline='') as src:
        rows = read_rows(src)
    roadmap = (PLANNING/'ROADMAP.md').read_text(encoding='utf-8').splitlines()
    backlog = (PLANNING/'BACKLOG.md').read_text(encoding='utf-8')
    count = validate(rows, roadmap, backlog)
    if args.pendencias:
        print(pending_table(rows))
        return
    verify_pending(backlog, rows)
    if args.item is not None:
        show_item(rows, args.item)
        return
    if args.modelo_tentativas:
        write_attempts(rows, sys.stdout)
        return
    if args.matriz_tentativas:
        report_attempts(rows, args.matriz_tentativas, matrix=True)
        return
    print(f'{len(rows)} fichas coerentes · {count} com resultado registrado')
    if args.tentativas:
        report_attempts(rows, args.tentativas)
    if args.artefatos:
        check_artifacts(backlog, rows)
    if args.pontas_qemu:
        check_endpoints(*args.pontas_qemu)
    print('Esta conferência de documentos não valida ensaios físicos.')


if __name__ == '__main__':
    try:
        main()
    except (KeyError, ValueError, OSError, csv.Error, zipfile.BadZipFile, zlib.error) as exc:
        raise SystemExit(f'Falha na conferência do backlog · {exc}') from None
