"""Validate the RAM kit and optionally compare two sanitized service records.

No device discovery, serial dependencies, network commands or device writes.
"""
import argparse
import contextlib
import io
import json
import lzma
from pathlib import Path
import re
import struct
import sys
import zipfile
import zlib

import image
import traffic_report
from bench_records import BITS, idle_readings, check_return, check_lan
from verify import LAN_SPEEDS, compare_fdt
from omci_profile import check_profile, check_sequence
from measurements import check_measurements, check_protection
from queue_routes import check_queues
from omci_descriptors import check_descriptors


RANGES = {
    'estado': (1, 7), 'onu_id': (0, 253), 'omcc_gem': (0, 4095),
    'alloc_id': (0, 4095), 'tcont': (0, 65535), 'gem': (0, 4095),
    'fila_us': (0, 65535), 'fila_ds': (0, 65535),
}
FIELDS = set(RANGES) | {'omci', 'criptografado', 'sem_tag', 'vlans'}


def unique(pairs):
    obj = dict(pairs)
    if len(obj) != len(pairs):
        raise ValueError('Campo repetido')
    return obj


def normalize(record, *, allow_unknown=False):
    if type(record) is not dict or set(record) != FIELDS:
        raise ValueError('Campos ausentes ou extras')
    for key, (low, high) in RANGES.items():
        value = record[key]
        if type(value) is not int or not low <= value <= high:
            raise ValueError('Valor inválido')
    vids = record['vlans']
    if (record['omci'] not in ('basico', 'estendido') or
            (type(record['criptografado']) is not bool and
             not (allow_unknown and record['criptografado'] is None)) or
            type(record['sem_tag']) is not bool or
            type(vids) is not list or len(vids) > 4094 or
            any(type(vid) is not int or not 1 <= vid <= 4094 for vid in vids) or
            len(set(vids)) != len(vids)):
        raise ValueError('Formato inválido')
    return dict(record, vlans=sorted(vids))


def compare(raw):
    pair = json.loads(raw, object_pairs_hook=unique)
    if type(pair) is not dict or set(pair) != {'olt', 'onu'}:
        raise ValueError('Esperadas duas leituras')
    return differences(normalize(pair['olt']), normalize(pair['onu']))


def parse_binding(raw):
    """Decode one complete kernel snapshot. Never merge separate sysfs reads."""
    line = raw.decode('ascii').removesuffix('\n').removesuffix('\r')
    tokens = line.split(' ')
    version = ['binding', 'epoch', 'revision', 'generation', *RANGES,
               'omci', 'criptografado', 'sem_tag', 'vlans']
    fields = [token.partition('=') for token in tokens]
    if ([key for key, _, _ in fields] != version or
            any(not sep or not value for _, sep, value in fields)):
        raise ValueError('Leitura de serviço incompleta')
    values = {key: value for key, _, value in fields}
    if (values['binding'] != 'v1' or values['estado'] != '5' or
            values['criptografado'] not in ('0', '1', '?') or values['sem_tag'] not in ('0', '1')):
        raise ValueError('Leitura de serviço inválida')

    def decimal(token):
        if not re.fullmatch('0|[1-9][0-9]{0,19}', token):
            raise ValueError('Número inválido')
        return int(token)

    session = {key: decimal(values[key]) for key in ('epoch', 'revision', 'generation')}
    if any(not 0 < n < 1 << (64 if key == 'epoch' else 32) for key, n in session.items()):
        raise ValueError('Sessão inválida')
    vids = [] if values['vlans'] == '-' else [decimal(v) for v in values['vlans'].split(',')]
    if vids != sorted(vids):
        raise ValueError('Ordem de VLANs inválida')
    record = {key: decimal(values[key]) for key in RANGES}
    record.update(omci=values['omci'], criptografado={'?': None, '0': False, '1': True}[values['criptografado']],
                  sem_tag=values['sem_tag'] == '1', vlans=vids)
    return session, normalize(record, allow_unknown=True)


def parse_wan(raw):
    line = raw.decode('ascii').removesuffix('\n').removesuffix('\r')
    m = re.fullmatch(r'wan=v([12]) vid=600 ifindex=([0-9]+) generation=([0-9]+) '
                     r'allowed=([01]) up=([01]) carrier=([01]) ipv4=([0-9]+)(?: stale=([01]))?', _line(line))
    if not m or (m[1] == '2') != (m[8] is not None):
        raise ValueError('Leitura de WAN incompleta')
    index, generation, allowed, up, carrier, ipv4 = map(_counter, m.groups()[1:7])
    stale = int(m[8]) if m[8] is not None else None
    if (index >= 1 << 31 or (not index and (up or carrier or ipv4)) or
            (not generation and allowed) or (carrier and not up) or (stale and (up or not ipv4))):
        raise ValueError('Estado de WAN inválido')
    return dict(ifindex=index, generation=generation, allowed=allowed, up=up, carrier=carrier, ipv4=ipv4,
                stale=stale)


def wan_issues(wan, session, service):
    """Additional checks only when the caller expects IPv4 on VID 600."""
    errors = []
    if wan['generation'] != session['generation']:
        errors.append('Geração da WAN diferente da concessão da ONU')
    if bool(wan['allowed']) != (600 in service['vlans']):
        errors.append('Autorização da VLAN 600 divergente')
    if not wan['ifindex']:
        errors.append('Interface da VLAN 600 ausente')
    elif wan['stale']:
        errors.append('Reabertura bloqueada · IPv4 da sessão anterior')
    elif not wan['allowed'] or not wan['carrier']:
        errors.append('IPv4 mantido com a VLAN inativa' if wan['ipv4'] else 'VLAN 600 inativa')
    elif not wan['ipv4']:
        errors.append('VLAN 600 sem endereço IPv4')
    return errors


def compare_capture(olt, onu, wan=None):
    expected = normalize(json.loads(olt, object_pairs_hook=unique))
    session, observed = parse_binding(onu)
    errors = differences(expected, observed)
    if wan is not None:
        errors.extend(wan_issues(parse_wan(wan), session, observed))
    return session, errors


def differences(a, b):
    errors = []
    for field in sorted(FIELDS):
        if field == 'criptografado' and b[field] is None:
            errors.append('Criptografia da ONU sem confirmação')
        elif a[field] != b[field]:
            errors.append(f'Divergência em {field}')
    for side, record in (('OLT', a), ('ONU', b)):
        if record['estado'] != 5:
            errors.append(f'{side} fora de O5')
        if record['alloc_id'] < 256 and record['alloc_id'] != record['onu_id']:
            errors.append(f'{side} com Alloc-ID incompatível')
        if record['omcc_gem'] == record['gem']:
            errors.append(f'{side} compartilha GEM de dados e gerenciamento')
        if not record['sem_tag'] and not record['vlans']:
            errors.append(f'{side} sem serviço Ethernet autorizado')
        if len(record['vlans']) > 17 or any(v >= 4084 for v in record['vlans']):
            errors.append(f'{side} fora dos limites de VLAN deste driver')
    return errors


PHASES = ('antes', 'durante', 'depois')
CAUSES = {'signal': 'sinal', 'supply': 'alimentação', 'isolation': 'isolamento',
          'watchdog': 'prazo de supervisão'}
GUARD_REASONS = {'none', 'timeout', 'supply', 'inhibit', 'profile', 'lane', 'qualify',
                 'signal', 'frame', 'isolation', 'dma', 'omcc', 'data', 'shutdown',
                 'activation', 'irq', 'watchdog'}
COUNTERS = {'dma': ('rx', 'tx', 'stalled', 'stale', 'recovered', 'expired'),
            'data': ('posted', 'completed', 'discarded', 'pending', 'busy', 'faults'),
            'ingress': ('accepted', 'stale', 'inactive', 'rejected'),
            'gtc': ('o5', 'to1', 'polled', 'irq_faults')}
RECOVERY_GROUPS = {'v1': ('dma', 'gtc'), 'v2': ('dma', 'gtc', 'data'),
                   'v3': ('dma', 'gtc', 'data', 'ingress'),
                   'v4': ('dma', 'gtc', 'data', 'ingress')}


def _line(value):
    if type(value) is not str or not re.fullmatch(r'[ -~]{1,1024}', value):
        raise ValueError('Linha inválida')
    return value


def _counter(value):
    if not re.fullmatch(r'0|[1-9][0-9]{0,9}', value) or int(value) >= 1 << 32:
        raise ValueError('Contador inválido')
    return int(value)


def _guard(value):
    m = re.fullmatch(r'guard=(idle|prepared|running|blocked) last=([a-z]+) phase=([0-7]) trips=([0-9]+)',
                     _line(value))
    if not m or m[2] not in GUARD_REASONS:
        raise ValueError('Proteção inválida')
    trips = _counter(m[4])
    if (m[2] == 'none') != (trips == 0) or (trips == 0 and m[3] != '0'):
        raise ValueError('Histórico inconsistente')
    return m[1], m[2], int(m[3]), trips


def _counters(group, value):
    names = COUNTERS[group]
    fields = _line(value).split(' ')
    if fields[0] != group + '=v1' or len(fields) != len(names) + 1:
        raise ValueError('Contadores incompletos')
    result = {}
    for name, token in zip(names, fields[1:]):
        key, _, number = token.partition('=')
        if key != name:
            raise ValueError('Ordem de contadores inválida')
        result[key] = _counter(number)
    return result


def _recovery_wan(trial, sessions, services, errors):
    """Follow the same VLAN device through withdrawal, cleanup and reopening."""
    def capture(phase, field='wan'):
        wan = parse_wan(_line(trial[phase][field]).encode('ascii'))
        if wan['stale'] is None:
            raise ValueError('Recuperação exige WAN v2')
        return wan

    before, lost, quiet = (capture(phase) for phase in PHASES)
    active = capture('depois', 'wan_ativa')
    if any(w['ifindex'] != before['ifindex'] for w in (lost, quiet, active)):
        errors.append('Interface da VLAN 600 mudou durante a recuperação')
    for phase, wan, session, service in zip(('Antes', 'Retomada'), (before, active), sessions, services):
        errors.extend(f'{phase} · {issue}' for issue in wan_issues(wan, session, service))
    if any(lost[k] for k in ('generation', 'allowed', 'up', 'carrier')):
        errors.append('WAN ainda ativa durante a falha')
    if lost['ipv4'] > before['ipv4'] or lost['stale'] != bool(lost['ipv4']):
        errors.append('IPv4 residual sem bloqueio coerente durante a falha')
    if (quiet['generation'] != sessions[1]['generation'] or not quiet['allowed'] or
            any(quiet[k] for k in ('up', 'carrier', 'ipv4', 'stale'))):
        errors.append('VLAN 600 sem pausa limpa na nova geração')
    return lost['ipv4']


def compare_recovery(raw, crc):
    """Three observations from one controller lifetime and one monitored outage."""
    return _recovery(json.loads(raw, object_pairs_hook=unique), crc)


def _recovery(trial, crc):
    if (type(trial) is not dict or set(trial) != {'recuperacao', 'crc32', 'motivo', *PHASES}
            or type(trial['recuperacao']) is not str or trial['recuperacao'] not in RECOVERY_GROUPS
            or type(trial['motivo']) is not str
            or trial['motivo'] not in CAUSES or type(trial['crc32']) is not str
            or not re.fullmatch('[0-9a-f]{8}', trial['crc32'])):
        raise ValueError('Ensaio inválido')
    errors, sessions, services, guards, history = [], [], [], [], []
    check_wan = trial['recuperacao'] == 'v4'
    groups = RECOVERY_GROUPS[trial['recuperacao']]
    if trial['crc32'] != crc:
        errors.append('CRC32 do ensaio diferente da imagem local')
    for phase in PHASES:
        row = trial[phase]
        expected = {'guard', 'onu', *groups}
        if check_wan:
            expected.add('wan')
            if phase == 'depois':
                expected.add('wan_ativa')
        if phase != 'durante':
            expected.add('olt')
        if type(row) is not dict or set(row) != expected:
            raise ValueError('Etapa inválida')
        guards.append(_guard(row['guard']))
        # The two 'stale' counters refer to independent rings.
        history.append({('ingress.' + k if group == 'ingress' else k): v
                        for group in groups for k, v in _counters(group, row[group]).items()})
        binding = _line(row['onu'])
        if phase == 'durante':
            if binding != 'binding=unavailable':
                parse_binding(binding.encode('ascii'))
                errors.append('Serviço ainda ativo durante a falha')
            continue
        session, observed = parse_binding(binding.encode('ascii'))
        sessions.append(session)
        services.append(observed)
        errors.extend(f'{phase.capitalize()} · {s}' for s in differences(normalize(row['olt']), observed))

    before, lost, after = guards
    cause = trial['motivo']
    if (before[0] != 'running' or lost != ('idle', cause, 5, before[3]+1)
            or after != ('running', cause, 5, lost[3])):
        errors.append('Proteção não confirma uma única falha em O5 e a retomada')
    for name in ('epoch', 'generation'):
        if sessions[1][name] <= sessions[0][name]:
            errors.append(f'Sessão sem avanço em {name}')
    # Revision is scoped to the epoch. A fresh O5 may use revision 4 again.
    a, b, c = history
    for name in a:
        if name != 'pending' and not a[name] <= b[name] <= c[name]:
            errors.append(f'Contador regressivo em {name}')
    # Saturating counters cannot prove that an event happened exactly
    # once, or that no new events occurred after reaching the limit.
    if any(row[3] == 0xffffffff for row in guards):
        errors.append('Contador de proteção saturado')
    for group in ('dma', 'gtc'):
        for field in COUNTERS[group]:
            if any(row[field] == 0xffffffff for row in history):
                errors.append(f'Contador saturado em {group}.{field}')
    if not a['o5'] or a['o5'] != b['o5'] or c['o5'] != b['o5'] + 1:
        errors.append('Histórico de O5 incompatível com uma reativação')
    if c['rx'] <= b['rx'] or c['tx'] <= b['tx']:
        errors.append('Sem avanço de RX e TX de gerenciamento após a falha')
    result = {'motivo': CAUSES[cause], 'antes': sessions[0], 'depois': sessions[1]}
    # These are counter deltas, not estimates of in-flight packets. An
    # accepted request need not produce a completed reply before teardown.
    result['gerenciamento'] = {
        'ate_falha': {k: b[k] - a[k] for k in ('rx', 'tx')},
        'retomada': {k: c[k] - b[k] for k in ('rx', 'tx')},
        'eventos': {k: c[k] - a[k] for k in ('stalled', 'stale', 'recovered', 'expired',
                                             'to1', 'irq_faults')},
    }
    if 'data' in groups:
        # A stopped service may still have mappings. The next generation
        # must wait for all of them. Collect the last sample before traffic
        # resumes, so no new submissions can mask a late completion.
        for phase, row in zip(PHASES, history):
            if row['pending'] >= 2048:
                raise ValueError('Ocupação de DMA inválida')
            total = row['completed'] + row['discarded'] + row['pending']
            if row['posted'] != min(total, 2**32 - 1):
                errors.append(f'{phase.capitalize()} · Saldo incoerente de descritores da PON')
        if any(c[field] == 2**32 - 1 for field in COUNTERS['data']):
            errors.append('Contador DMA de dados saturado')
        if c['pending'] or c['discarded'] - b['discarded'] != b['pending']:
            errors.append('Descritores pendentes sem descarte confirmado na reativação')
        if b['posted'] != c['posted'] or b['completed'] != c['completed']:
            errors.append('Atividade de TX da PON durante o intervalo de pausa')
        if a['faults'] != c['faults']:
            errors.append('Falha de DMA de dados durante o ensaio')
        result['pendentes_na_falha'] = b['pending']
    if 'ingress' in groups:
        if any(c['ingress.' + k] == 2**32 - 1 for k in COUNTERS['ingress']):
            errors.append('Contador de recepção de dados saturado')
        if c['ingress.accepted'] != b['ingress.accepted']:
            errors.append('Atividade de RX da PON durante o intervalo de pausa')
        if b['ingress.inactive'] >= a['ingress.inactive']:
            result['descartes_sem_servico'] = b['ingress.inactive'] - a['ingress.inactive']
    if check_wan:
        result['ipv4_na_falha'] = _recovery_wan(trial, sessions, services, errors)
    return result, errors


def qemu_series(raw, crc, *, captures=None):
    """Check the four v4 exports of one guest run, without extracting files."""
    results, errors = [], []
    previous = profile = None
    with zipfile.ZipFile(io.BytesIO(raw)) as archive:
        members = archive.infolist()
        if len(members) != len(CAUSES):
            raise ValueError('Série incompleta')
        for cause, member in zip(CAUSES, members):
            if (member.compress_type != zipfile.ZIP_STORED or member.flag_bits or
                    member.file_size != member.compress_size or not 0 < member.file_size <= 16384):
                raise ValueError('Formato diferente do exportado pelo QEMU')
            trial = json.loads(archive.read(member), object_pairs_hook=unique)
            summary, issues = _recovery(trial, crc)
            if (trial['recuperacao'] != 'v4' or trial['motivo'] != cause or
                    member.orig_filename != f"qemu-{trial['crc32']}-{cause}.json"):
                raise ValueError('Ordem ou versão inesperada da série')
            before, after = trial['antes'], trial['depois']
            start, end = summary['antes'], summary['depois']
            if end != dict(start, epoch=start['epoch'] + 1, generation=start['generation'] + 1):
                issues.append('Reativação fora da sequência do QEMU')
            if any(summary.get(k) != 1 for k in
                   ('pendentes_na_falha', 'descartes_sem_servico', 'ipv4_na_falha')):
                issues.append('Falta evidência de DMA pendente, descarte de RX ou IPv4 residual')
            # Only the guest schedules a deferred request on three of
            # the four outages. Its reactivation exchanges a T-CONT Set
            # and a GEM Create, with exactly one completion for each.
            mgmt = summary['gerenciamento']
            if mgmt['ate_falha'] != {'rx': int(cause != 'isolation'), 'tx': 0}:
                issues.append('Contadores OMCC incompatíveis com a retirada do canal')
            if mgmt['retomada'] != {'rx': 2, 'tx': 2}:
                issues.append('Retomada sem os dois pares de mensagens OMCI previstos')
            for field, delta in mgmt['eventos'].items():
                if delta:
                    issues.append(f'Evento adicional na recuperação virtual em {field}')
            for phase in PHASES:
                dm = _counters('dma', trial[phase]['dma'])
                if dm['tx'] > dm['rx']:
                    issues.append(f'{phase.capitalize()} · Mais respostas OMCC do que pedidos aceitos')
            if profile is None:
                profile = normalize(before['olt'])
                if profile['vlans'] != [600] or profile['sem_tag'] or profile['criptografado']:
                    issues.append('Serviço diferente do perfil simulado na VLAN 600')
            if any(normalize(row['olt']) != profile for row in (before, after)):
                issues.append('Perfil da OLT virtual mudou durante a série')
            if previous is not None:
                last = results[-1]['depois']
                # The GEM readback tests replace grants within the same O5.
                if (start['epoch'] != last['epoch'] or start['revision'] != last['revision']
                        or start['generation'] < last['generation']
                        or _guard(before['guard']) != _guard(previous['guard'])
                        or _counters('gtc', before['gtc'])['o5'] != _counters('gtc', previous['gtc'])['o5']
                        or parse_wan(before['wan'].encode())['ifindex'] !=
                           parse_wan(previous['wan_ativa'].encode())['ifindex']):
                    issues.append('Sessão, proteção ou interface descontínua entre falhas')
                for group in COUNTERS:
                    a = _counters(group, previous[group])
                    b = _counters(group, before[group])
                    if any(b[k] < a[k] for k in a if k != 'pending'):
                        issues.append(f'Contadores de {group} regrediram entre falhas')
            errors.extend(f'{CAUSES[cause]} · {issue}' for issue in issues)
            results.append(summary)
            if captures is not None:
                captures.append(trial)
            previous = after
    return results, errors


def _path_counts(row):
    return {**_counters('data', row['data']), **_counters('ingress', row['ingress'])}


def _path_wan(sample, session, issues):
    expected = dict(ifindex=sample['index'], generation=session['generation'], allowed=1,
                    up=1, carrier=1, ipv4=1, stale=0)
    states = [parse_wan(line.encode('ascii')) for line in (
        sample['initial'], sample['active'], sample['last'], *sample.get('leases', []))]
    first, active, end, *leases = states
    retired = dict(expected, generation=0, allowed=0, up=0, carrier=0, stale=1)
    if (first != dict(expected, up=0, carrier=0, ipv4=0) or active != expected or
            end != (retired if sample['fault'] else expected) or
            any(wan != expected for wan in leases) or sample['generation'] != expected['generation']):
        issues.append('WAN, DHCP e geração divergentes')


def _path_history(sample, previous, ports, profile):
    issues = []
    dev, index = sample['dev'], sample['index']
    session, service = parse_binding(sample['binding'].encode('ascii'))
    sample['session'] = session
    if not 0 < index < (1 << 31) or index != ports.setdefault(dev, index) or len(set(ports.values())) != len(ports):
        issues.append('Índice de interface mudou ou foi reutilizado')
    expected = profile if sample['grant'] <= 2 else dict(profile, sem_tag=False, vlans=[600])
    if differences(expected, service):
        issues.append('Serviço diferente do perfil do QEMU')
    if sample['dhcp']:
        _path_wan(sample, session, issues)
    for phase in ('before', 'after'):
        if sample[phase]['onu'] != sample['binding']:
            issues.append('Concessão mudou durante a medição')
    before, after = (_path_counts(sample[k]) for k in ('before', 'after'))
    sample['tx'] = after['completed'] - before['completed']
    sample['rx'] = after['accepted'] - before['accepted']
    # A lower bound: 32 echoes, 32 simultaneous UDP datagrams, MTU,
    # DNS and at least ceil(163840 / 1460) segments in each direction.
    if min(sample['tx'], sample['rx']) < 179:
        issues.append('Contadores insuficientes para a carga transferida')
    if (any(c['pending'] or c['posted'] != c['completed'] + c['discarded'] or
            max(c.values()) == 2**32 - 1 for c in (before, after)) or
            any(before[k] != after[k] for k in before if k not in ('posted', 'completed', 'accepted'))):
        issues.append('Erro, descarte ou saldo incorreto de descritores')
    p50, p95, up, down = sample['times']
    dns = [stamp for stamp, _ in sample['dns']]
    # Nearest ranks 16 and 31 of 32 samples imply a minimum elapsed
    # time. The four transfers and the echoes run one after another.
    minimum_ns = up + down + sample['tcp'] + sample['udp'] + 15*p50 + 2*p95
    if p50 > p95 or dns[0] - sample['ready'] < minimum_ns:
        issues.append('Tempos de tráfego incompatíveis com o intervalo medido')
    if (any(device != index for _, device in sample['dns']) or
            any(b <= a for a, b in zip(dns, dns[1:]))):
        issues.append('Resposta DNS em interface divergente ou consulta repetida')
    if sample['fault'] and not dns[-1] < sample['start'] < sample['closed']:
        issues.append('Falha fora da janela de tráfego')
    if previous:
        if sample['ready'] <= previous.get('closed', previous['dns'][-1][0]):
            issues.append('Relógio sem avanço entre rodadas')
        old = previous['session']
        if sample['grant'] != previous['grant']:
            if session['generation'] <= old['generation'] or session['epoch'] < old['epoch']:
                issues.append('Sessão ou geração anterior reutilizada')
            if previous['fault'] and session != dict(old, epoch=old['epoch']+1, generation=old['generation']+1):
                issues.append('Sessão não renovada após falha')
        last = _path_counts(previous['after'])
        if any(before[k] < last[k] for k in before):
            issues.append('Contadores regrediram entre rodadas')
    return issues


def _match_outage(current, following, trial):
    before, lost, restored = (trial[p] for p in PHASES)
    if (before['onu'] != current['binding'] or restored['onu'] != following['binding'] or
            before['wan'] != current['active'] or lost['wan'] != current['last'] or
            restored['wan'] != following['initial'] or restored['wan_ativa'] != following['active']):
        return False
    # Recovery counters bracket the first transfer, the withdrawal,
    # and the next grant just before the next DHCP exchange.
    history = [_path_counts(row) for row in (before, current['before'], current['after'],
                                             lost, restored, following['before'])]
    return all(a[k] <= b[k] for a, b in zip(history, history[1:]) for k in a if k != 'pending')


def compare_traffic(raw, crc, series=None):
    """Review one guest run. Optionally match its exact four recovery records."""
    doc = json.loads(raw, object_pairs_hook=unique)
    samples = traffic_report.decode(doc)
    errors, ports, trials = [], {}, []
    if doc['crc32'] != crc:
        errors.append('CRC32 do tráfego diferente da imagem local')
    if series is not None:
        if doc['serie_sha256'] != image.sha(series):
            errors.append('ZIP de recuperação diferente do registrado na execução')
        _, issues = qemu_series(series, crc, captures=trials)
        errors.extend(issues)
    profile = normalize(json.loads(read_local(image.HERE/'gpon/exemplo-olt.json'), object_pairs_hook=unique))
    previous = None
    for i, sample in enumerate(samples):
        issues = _path_history(sample, previous, ports, profile)
        if sample['fault'] and trials:
            trial = trials[list(CAUSES).index(sample['fault'])]
            if not _match_outage(sample, samples[i+1], trial):
                issues.append('Tráfego fora das leituras de recuperação do ZIP')
        errors.extend(f'Rodada {i+1} · {issue}' for issue in issues)
        previous = sample
    return dict(traffic_report.summarize(samples, CAUSES), serie_conferida=bool(trials) and not errors), errors


def compare_ports(records, sha256):
    """Review saved guarded status samples without reading host interfaces."""
    if not 1 <= len(records) <= 4:
        raise ValueError('Use de um a quatro relatórios')
    ports, issues = {}, []
    counters = {'rx_packets', 'tx_packets', 'rx_errors', 'tx_errors', 'rx_dropped', 'tx_dropped'}
    for i, raw in enumerate(records, 1):
        doc = json.loads(raw, object_pairs_hook=unique)
        if (type(doc) is not dict or doc.get('driver') != 'UF-WIFI GPON monitor v3'
                or type(doc.get('samples')) is not list or len(doc['samples']) != 3
                or any(type(s) is not dict or type(s.get(k)) is not int or s[k] & ~0x2f
                       for s in doc['samples'] for k in ('link_mask', 'active_mask', 'forced_mask'))):
            raise ValueError('Relatório do monitor inválido')
        if doc.get('image_sha256') != sha256:
            issues.append(f'Relatório {i} · Imagem de RAM diferente')
        link = doc.get('ethernet')
        if link is None or (type(link) is dict and link.get('verified') is False):
            issues.append(f'Relatório {i} · Teste Ethernet ausente ou incompleto')
            continue
        required = {'verified', 'port', 'speed_mbps', 'duplex', 'requested', 'received', 'board', 'pc'}
        if (type(link) is not dict or set(link) - {'gmac_before', 'gmac_after'} != required
                or link['verified'] is not True or type(link['port']) is not str
                or not re.fullmatch(r'lan[1-4]', link['port']) or link['duplex'] not in ('full', 'half')
                or type(link['speed_mbps']) is not int or not 0 < link['speed_mbps'] < 0xffffffff
                or type(link['requested']) is not int or link['requested'] != 3
                or type(link['received']) is not int or not 0 <= link['received'] <= 3):
            raise ValueError('Leitura de porta inválida')
        port = link['port']
        if port in ports:
            issues.append(f'{port} · Porta repetida')
        if link.get('gmac_before') != 'matched' or link.get('gmac_after') != 'matched':
            issues.append(f'{port} · Anéis compartilhados do GMAC sem confirmação antes e depois')
        bit = 1 << (int(port[-1]) - 1)
        if any((s['link_mask'] & 0xf) != bit for s in doc['samples']):
            issues.append(f'{port} · Enlace ausente, trocado ou com outra LAN ativa')
        if any(not s['active_mask'] & bit or s['forced_mask'] & bit for s in doc['samples']):
            issues.append(f'{port} · Porta inativa ou enlace forçado na amostra')
        if link['speed_mbps'] not in LAN_SPEEDS:
            issues.append(f'{port} · Velocidade fora das opções de LAN do UF-WIFI')
        if link['received'] != 3:
            issues.append(f'{port} · Respostas incompletas')
        for side, label in (('board', 'ONU'), ('pc', 'PC')):
            values = link[side]
            if (type(values) is not dict or set(values) != counters or
                    any(type(v) is not int or not 0 <= v < 1 << 64 for v in values.values())):
                raise ValueError('Contadores Ethernet inválidos')
            if min(values['rx_packets'], values['tx_packets']) < 3:
                issues.append(f'{port} · {label} · Tráfego insuficiente')
            if any(v for k, v in values.items() if not k.endswith('_packets')):
                issues.append(f'{port} · {label} · Erro ou descarte')
        ports[port] = {k: link[k] for k in ('speed_mbps', 'duplex', 'received', 'board', 'pc')}
    for i in range(1, 5):
        if f'lan{i}' not in ports:
            issues.append(f'lan{i} · Sem medição completa')
    return ports, issues


def read_local(path, *, limit=65536):
    if not path.is_file() or path.stat().st_size > limit:
        raise ValueError('Arquivo inválido')
    with path.open('rb') as file:
        data = file.read(limit+1)
    if len(data) > limit:
        raise ValueError('Arquivo muito grande')
    return data


def report():
    with contextlib.redirect_stdout(io.StringIO()):
        blob, kernel = image.verified_image()
    # image.verified_image checks the embedded DT, kernel config, rootfs,
    # boot ranges, checksums and local copies, independent of the host OS.
    return {
        'crc32': f'{zlib.crc32(blob):08x}', 'bytes': len(blob),
        'sha256': image.sha(blob), 'kernel_bytes': len(kernel),
        'kernel_notes_sha256': image.sha(image.kernel_notes(kernel)),
        'verificacoes': [
            'Imagem MIPS, CRC, SHA-256 e endereços de RAM conferidos',
            'Barramento /soc com tradução de endereços e intervalos de registradores conferidos',
            'GMAC0 ligado à porta CPU 9 no DTB, com interrupção, clock e reset conferidos',
            'GPIO ópticos reservados, dois controladores I²C desativados e sem clientes',
            'Quatro portas LAN e CPU 9 na árvore, porta 5 fora da bridge',
            'Kernel sem MTD e sem ferramentas de gravação no sistema de RAM',
            'Rádio desativado e pon0.600 sem ativação automática',
        ],
        'ensaio_fisico': False,
    }


def print_management(counts):
    cut, restored = counts['ate_falha'], counts['retomada']
    print(f"  OMCC · variação até a falha · RX {cut['rx']} · TX {cut['tx']} · "
          f"variação na retomada · RX {restored['rx']} · TX {restored['tx']}")
    for field, delta in counts['eventos'].items():
        if delta:
            print(f'  Variação adicional · {field} · {delta}')


def main():
    parser = argparse.ArgumentParser(description='Conferir a imagem de RAM sem consultar a placa.')
    parser.add_argument('--comparar', type=Path, help='JSON local com leituras de OLT e ONU sem credenciais')
    parser.add_argument('--olt', type=Path, help='JSON local com uma leitura da OLT, sem credenciais')
    parser.add_argument('--onu', type=Path, help='Arquivo com uma linha de uf-gpon binding')
    parser.add_argument('--wan', type=Path, help='Com --olt e --onu, conferir IPv4 na VLAN 600 usando uf-gpon wan')
    parser.add_argument('--filas', type=Path, help='Com --olt e --onu, conferir uma leitura ou o ciclo de reserva das filas')
    parser.add_argument('--descritores-omci', type=Path, help='Conferir controles GMAC sem endereços ou pacotes, opcionalmente com --olt e --onu')
    parser.add_argument('--recuperacao', type=Path, help='JSON local com leituras antes, durante e depois de uma falha')
    parser.add_argument('--serie-qemu', type=Path, help='Conferir as quatro recuperações do ZIP de uma execução do QEMU')
    parser.add_argument('--trafego', type=Path, help='Conferir medições do QEMU, opcionalmente com --serie-qemu')
    parser.add_argument('--perfil-omci', type=Path, help='Conferir classes, instâncias e máscaras do perfil de teste')
    parser.add_argument('--sequencia-omci', type=Path, help='Conferir a ordem de uma sequência OMCI a partir da MIB inicial')
    parser.add_argument('--medicoes', type=Path, help='Comparar leituras ópticas já coletadas e suas incertezas')
    parser.add_argument('--protecao', type=Path, help='Conferir proteção, prazos e histórico de falhas em quatro ou sete ensaios')
    parser.add_argument('--portas', type=Path, nargs='+', help='Conferir os relatórios de LAN1 a LAN4 já coletados')
    parser.add_argument('--matriz-lan', type=Path, help='Comparar vazão, perda e recuperação dos quatro conectores, opcionalmente com --portas')
    parser.add_argument('--amostras', type=Path, help='Conferir três leituras do controlador e a transcrição do LuCI')
    parser.add_argument('--retorno', type=Path, help='Comparar registros antes, em RAM e após o retorno')
    parser.add_argument('--arvore', type=Path, help='Comparar uma cópia binária local de até 16 KiB com o DTB da imagem de RAM')
    parser.add_argument('--json', action='store_true', help='Exibir o resultado em JSON')
    args = parser.parse_args()
    if bool(args.olt) != bool(args.onu) or sum(map(bool, (
            args.comparar, args.olt or args.descritores_omci, args.recuperacao,
            args.perfil_omci, args.sequencia_omci, args.medicoes,
            args.serie_qemu or args.trafego, args.portas or args.matriz_lan,
            args.amostras, args.retorno, args.protecao, args.arvore))) > 1:
        parser.error('Use uma comparação por vez. Use --olt e --onu sempre juntos.')
    if args.portas and len(args.portas) > 4:
        parser.error('Use até quatro relatórios de portas')
    if args.wan and not args.onu:
        parser.error('--wan exige --olt e --onu')
    if args.filas and not args.onu:
        parser.error('--filas exige --olt e --onu')
    try:
        result = report()
        binding = queues_doc = None
        if args.arvore:
            result['arvore'], result['divergencias'] = compare_fdt(
                image.TREE.read_bytes(), read_local(args.arvore, limit=16384))
        elif args.amostras:
            result['leituras'], result['divergencias'] = idle_readings(
                json.loads(read_local(args.amostras), object_pairs_hook=unique),
                result['crc32'], result['kernel_notes_sha256'])
        elif args.retorno:
            result['retorno'], result['divergencias'] = check_return(
                json.loads(read_local(args.retorno), object_pairs_hook=unique), result['crc32'])
        elif args.portas or args.matriz_lan:
            result['divergencias'] = []
            if args.portas:
                result['portas'], result['divergencias'] = compare_ports(
                    [read_local(p) for p in args.portas], result['sha256'])
            if args.matriz_lan:
                matrix, issues = check_lan(json.loads(read_local(args.matriz_lan), object_pairs_hook=unique),
                                           result['crc32'], result.get('portas'))
                result['divergencias'].extend(issues)
                matrix['portas_conferidas'] = bool(args.portas and not result['divergencias'])
                result['matriz_lan'] = matrix
        elif args.trafego:
            result['trafego'], result['divergencias'] = compare_traffic(
                read_local(args.trafego), result['crc32'],
                read_local(args.serie_qemu) if args.serie_qemu else None)
        elif args.serie_qemu:
            result['serie_qemu'], result['divergencias'] = qemu_series(
                read_local(args.serie_qemu), result['crc32'])
        elif args.protecao:
            result['protecao'], result['divergencias'] = check_protection(
                json.loads(read_local(args.protecao), object_pairs_hook=unique), result['crc32'], _guard)
        elif args.medicoes:
            result['medicoes'], result['divergencias'] = check_measurements(
                json.loads(read_local(args.medicoes), object_pairs_hook=unique), result['crc32'])
        elif args.perfil_omci or args.sequencia_omci:
            analyze = check_sequence if args.sequencia_omci else check_profile
            result['perfil_omci'], result['divergencias'] = analyze(
                json.loads(read_local(args.perfil_omci or args.sequencia_omci), object_pairs_hook=unique))
        elif args.comparar:
            result['divergencias'] = compare(read_local(args.comparar))
        elif args.olt:
            wan = read_local(args.wan) if args.wan else None
            onu = read_local(args.onu)
            result['sessao'], result['divergencias'] = compare_capture(
                read_local(args.olt), onu, wan)
            binding = parse_binding(onu)
            if args.filas:
                queues_doc = json.loads(read_local(args.filas), object_pairs_hook=unique)
                result['filas'], issues = check_queues(
                    queues_doc, result['crc32'], result['sessao'], binding[1])
                result['divergencias'].extend(issues)
            if wan is not None:
                result['wan_incluida'] = True
        elif args.recuperacao:
            result['recuperacao'], result['divergencias'] = compare_recovery(
                read_local(args.recuperacao), result['crc32'])
        if args.descritores_omci:
            result['descritores_omci'], issues = check_descriptors(
                json.loads(read_local(args.descritores_omci), object_pairs_hook=unique),
                result['crc32'], binding, queues_doc)
            result.setdefault('divergencias', []).extend(issues)
    except (ValueError, OSError, KeyError, IndexError, RecursionError, zlib.error, lzma.LZMAError,
            struct.error, zipfile.BadZipFile, NotImplementedError, EOFError):
        print('Falha ao verificar a imagem ou a comparação. Confira o kit e os arquivos de entrada.',
              file=sys.stderr)
        return 2
    if args.json:
        print(json.dumps(result, ensure_ascii=False, indent=2))
    else:
        print(f"UF-WIFI em RAM · CRC32 {result['crc32']} · {result['bytes']} bytes")
        for item in result['verificacoes']:
            print('[x]', item)
        if 'arvore' in result:
            dt = result['arvore']
            print(f"Árvore local · {dt['nos']} nós · {dt['propriedades']} propriedades · "
                  f"{dt['propriedades_initrd']} propriedades adicionais de initrd aceitas")
            print('Cópia idêntica ao DTB do kit' if dt['bytes_identicos'] else 'Cópia com diferenças binárias')
            print('O arquivo não confirma a origem da captura nem o estado elétrico da placa.')
        if 'leituras' in result:
            records = result['leituras']
            print('Leituras em repouso · origem declarada ·', records['origem'])
            keys = ('perfil', 'modo', 'rst_done', 'soft_rst', *BITS)
            print('Nº', *keys, sep=' | ')
            for i, row in enumerate(records['amostras'], 1):
                print(i, *(row[k] if row[k] is not None else '?' for k in keys), sep=' | ')
        if 'retorno' in result:
            print('Retorno · origem declarada ·', result['retorno']['origem'])
            for phase, version in result['retorno']['versoes'].items():
                print(phase, '·', version or '?')
        if 'sessao' in result:
            s = result['sessao']
            print(f"Sessão {s['epoch']} · revisão {s['revision']} · geração {s['generation']}")
        if result.get('wan_incluida'):
            print('Comparação adicional de IPv4 na VLAN 600')
        if 'descritores_omci' in result:
            descriptors = result['descritores_omci']
            print('Descritores OMCI · origem declarada ·', descriptors['origem'],
                  '· leituras de RX', descriptors['leituras_rx'], '· sem validação física')
            for direction, counts in descriptors['por_sentido'].items():
                print(direction.upper(), '· básico', counts['basico'], '· estendido', counts['estendido'])
        if 'filas' in result:
            queues = result['filas']
            print('Filas · origem declarada ·', queues['origem'],
                  '· rota', queues['rota'] or '?', 'de', queues['rotas'])
            if 'ciclo_conferido' in queues:
                print('Da reserva à parada ·', queues['leituras'], 'leituras ·',
                      queues['supervisoes'], 'de supervisão ·',
                      'ciclo conferido' if queues['ciclo_conferido'] else 'ciclo divergente')
                print('Drenagem de RX e TX nas fases fechadas ·',
                      'conferida' if queues['drenagem_conferida'] else 'sem confirmação')
        if 'protecao' in result:
            protection = result['protecao']
            print('Proteção do transceptor · origem declarada ·', protection['origem'])
            if protection['formato'] != 'v3':
                print('Formato anterior sem conferência dos prazos do controlador e da segunda leitura de corte.')
            elif not protection['gpio_informado']:
                print('Prazos GPIO ausentes. Os intervalos de retorno são apenas informativos.')
            else:
                print('Prazos de retorno GPIO informados. A conferência inclui a incerteza dos dois instantes.')
            for name, trial in protection['ensaios'].items():
                print(name, '·', trial['eventos'], 'eventos · estado final ·', trial['estado_final'])
                spans = trial.get('intervalos_us')
                if spans:
                    print(f"  Estabilização ≥ {spans['estabilizacao_min']} µs · "
                          f"partida ≤ {spans['partida_max']} µs · desligamento ≤ {spans['desligamento_max']} µs")
                    if 'parada_controlador_max_us' in trial:
                        print(f"  Do início da parada à segunda confirmação de corte ≤ {trial['parada_controlador_max_us']} µs")
                        feedback = trial['retorno_energia_us']
                        print(f"  Do pedido à primeira confirmação · presença ≤ {feedback['presente_max']} µs · "
                              f"ausência ≤ {feedback['ausente_max']} µs")
                        if feedback['ausente_antes_do_corte']:
                            print('  O registro já indicava alimentação ausente antes do comando de corte.')
            print('Mantenha a fibra desconectada. Esta comparação não autoriza emissão.')
        if 'medicoes' in result:
            readings = result['medicoes']
            print('Medições ópticas · origem declarada ·', readings['origem'])
            for key in ('rx', 'tx'):
                delta = readings.get(key + '_erro_max_db')
                if delta is not None:
                    print(f'{key.upper()} · desvio máximo com incerteza · {delta} dB')
            print('Mantenha a fibra desconectada. Esta comparação não autoriza emissão.')
        if 'perfil_omci' in result:
            profile = result['perfil_omci']
            print(f"Perfil OMCI · inventário {profile['inventario']} · {profile['pedidos']} pedidos")
            if args.sequencia_omci:
                if not profile['sequencia']:
                    print('Estrutura incompatível. A ordem dos pedidos ficou sem análise.')
                for upload in profile['leituras_mib']:
                    print(f"MIB · pedido {upload['pedido']} · {upload['formato']} · "
                          f"{upload['lidas']}/{upload['linhas']} linhas solicitadas")
                for step in profile['sequencia']:
                    if step['operacao'] in ('create', 'delete', 'mib_reset'):
                        print(f"Pedido {step['pedido']} · {step['operacao']} · classe {step['classe']} · "
                              f"classes dinâmicas após o pedido · {step['classes_dinamicas']}")
                print('A análise parte da MIB inicial. Valores e tempos exigem ensaio separado.')
            else:
                print('A análise considera a estrutura dos pedidos. Valores e sequência exigem ensaio separado.')
        if 'trafego' in result:
            traffic = result['trafego']
            print('QEMU · 11 rodadas virtuais ·', traffic['ecos_udp'], 'ecos UDP ·',
                  traffic['consultas_dns'], 'consultas DNS')
            print('Nº | Interface | Geração | RTT p50/p95 (ms) | TCP ↑/↓ (Mbit/s) | TCP simultâneo por sentido')
            for row in traffic['rodadas']:
                udp, tcp = row['udp'], row['tcp']
                print(row['rodada'], row['interface'], row['sessao']['generation'],
                      f"{udp['p50_ns']/1e6:.3f}/{udp['p95_ns']/1e6:.3f}",
                      f"{tcp['subida_mbps']:.3f}/{tcp['descida_mbps']:.3f}",
                      row['tcp_duplex']['mbps_por_sentido'], sep=' | ')
            for fault in traffic['falhas']:
                print(f"{fault['motivo']} · interface fechada em {fault['fechamento_ns']/1e6:.3f} ms · "
                      f"nova troca UDP em {fault['retomada_ns']/1e9:.3f} s")
            if traffic['serie_conferida']:
                print('[x] Tráfego e quatro recuperações do mesmo ZIP conferidos')
            elif not args.serie_qemu:
                print('ZIP de recuperação ausente. Use --serie-qemu para cruzar os registros.')
        for r in result.get('serie_qemu', ()):
            print(f"QEMU · {r['motivo']} · sessão {r['antes']['epoch']} → {r['depois']['epoch']} · "
                  f"geração {r['antes']['generation']} → {r['depois']['generation']}")
            print_management(r['gerenciamento'])
        for port, link in sorted(result.get('portas', {}).items()):
            print(f"{port} · {link['speed_mbps']} Mbit/s · {link['duplex']} duplex · {link['received']}/3 respostas")
        if 'matriz_lan' in result:
            matrix = result['matriz_lan']
            print('Matriz LAN · origem declarada ·', matrix['origem'])
            for row in matrix['portas']:
                print(f"Conector {row['conector']} · {row['porta']} · PHY {row['phy']} · retorno em {row['retorno_ms']} ms")
                for when in ('antes', 'depois'):
                    sample = row[when]
                    print(f"  {when} · {sample['velocidade_mbps']} Mbit/s · {sample['duplex']} duplex")
                    for key, name in (('pc_para_onu', 'PC → ONU'), ('onu_para_pc', 'ONU → PC')):
                        path = sample[key]
                        print(f"    {name} · {path['mbps']} Mbit/s · perda {path['perda_ppm']} ppm")
            if not args.portas:
                print('A negociação ainda não foi cruzada com os quatro relatórios de --portas.')
        if 'recuperacao' in result:
            r = result['recuperacao']
            print(f"Falha de {r['motivo']} · sessão {r['antes']['epoch']} → {r['depois']['epoch']}")
            print_management(r['gerenciamento'])
            if 'pendentes_na_falha' in r:
                print(f"Descritores de dados pendentes na falha · {r['pendentes_na_falha']}")
            if 'descartes_sem_servico' in r:
                print(f"Quadros descartados com o serviço inativo · {r['descartes_sem_servico']}")
            if 'ipv4_na_falha' in r:
                print(f"Endereços IPv4 na VLAN 600 durante a falha · {r['ipv4_na_falha']}")
        if 'divergencias' in result:
            for item in result['divergencias']:
                print('[ ]', item)
            if not result['divergencias'] and 'perfil_omci' in result:
                print('[x] Estrutura compatível com o inventário declarado')
            elif not result['divergencias']:
                print('[x] Leituras coerentes nos campos comparados')
        print('Verificação local. Não comprova registro, criptografia ou tráfego físico.')
    return 1 if result.get('divergencias') else 0


if __name__ == '__main__':
    sys.exit(main())
