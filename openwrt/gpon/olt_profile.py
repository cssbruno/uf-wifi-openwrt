"""Cross-check a sanitized lab plan, the OMCI sequence and the GMAC queue offer.

Only local files. No connection to the OLT, credential input, programming
or acceptance of a physical test. No private labels appear in the output.
"""
import argparse
from contextlib import redirect_stdout
from io import BytesIO, StringIO
import json
from pathlib import Path
import re
import sys
import zipfile
import zlib

import queue_profile
import gem_history
from bench_records import fields
from omci_profile import check_sequence
from queue_profile import offline
from queue_routes import LIMITS


def integer(low, high):
    return lambda v: type(v) is int and low <= v <= high


def label(v):
    return type(v) is str and 0 < len(v) <= 96 and v.isprintable() and v == v.strip()


def flag(v):
    return type(v) is bool


def assignment(k, v):
    if v == 'dinamico':
        return True
    if k == 'alloc_id':
        return v == 'onu_id' or integer(256, 4095)(v)
    return integer(*offline.RANGES[k])(v)


RULES = {
    'olt': dict.fromkeys(('fabricante', 'modelo', 'versao', 'porta', 'perfil'), label),
    'registro': {
        'metodo': lambda v: v in ('somente_sn', 'sn_com_senha', 'outro'),
        'escopo_confirmado': flag, 'cadastro_proprio': flag, 'leitura_olt': flag,
    },
    'atribuicoes': {k: (lambda v, name=k: assignment(name, v))
                    for k in ('onu_id', 'omcc_gem', 'alloc_id', 'gem')},
    'servico': {
        **{k: integer(0, LIMITS[k]) for k in queue_profile.KEY},
        'gal': lambda v: v == 'ausente' or integer(1, 65535)(v),
        'iw': lambda v: v == 'ausente' or integer(1, 65535)(v),
        'sem_tag': flag, 'criptografado': flag,
        'vlans': lambda v: (type(v) is list and len(v) <= 17 and
                            all(integer(1, 4083)(n) for n in v) and v == sorted(set(v))),
        'omci': lambda v: v in ('basico', 'estendido'),
        'inventario': lambda v: v in ('ausente', 'basico', 'estendido'),
    },
    'acesso': {'metodo': lambda v: v in ('dhcpv4', 'estatico', 'pppoe', 'outro'),
               'vlan': integer(0, 4083)},
    'metas': {'mtu_ip': integer(1, 65535), 'subida_min_kbit_s': integer(1, 2**32-1),
              'descida_min_kbit_s': integer(1, 2**32-1), 'perda_max_ppm': integer(0, 1000000),
              'rtt_p95_max_us': integer(1, 2**32-1)},
}


def inspect_plan(plan, crc):
    fields(plan, ('formato', 'origem', 'crc32', *RULES))
    if (plan['formato'] != 'perfil-olt-v1' or plan['origem'] not in (None, 'simulacao', 'bancada') or
            type(crc) is not str or not re.fullmatch('[0-9a-f]{8}', crc)):
        raise ValueError('Origem, formato ou imagem inválida')
    missing, issues = [], []
    if plan['origem'] is None:
        missing.append('origem')
    image = plan['crc32']
    if image is None:
        missing.append('crc32')
    elif type(image) is not str or not re.fullmatch('[0-9a-f]{8}', image):
        raise ValueError('CRC32 inválido')
    elif image != crc:
        issues.append('Perfil de outra imagem de RAM')
    for group, rules in RULES.items():
        fields(plan[group], rules)
        for key, valid in rules.items():
            value = plan[group][key]
            if value is None:
                missing.append(f'{group}.{key}')
            elif not valid(value):
                raise ValueError(f'Campo inválido em {group}.{key}')
    registration = plan['registro']
    for key in ('escopo_confirmado', 'cadastro_proprio', 'leitura_olt'):
        if registration[key] is False:
            issues.append(f'Registro · {key} sem confirmação')
    if registration['metodo'] == 'outro':
        issues.append('Registro · verificar suporte ao método adicional')
    if plan['acesso']['metodo'] == 'outro':
        issues.append('Acesso · definir o método de teste')
    service = plan['servico']
    ids = plan['atribuicoes']
    if type(ids['gem']) is int and ids['gem'] == ids['omcc_gem']:
        issues.append('Mesmo GEM para dados e gerenciamento')
    if service['omci'] == 'estendido' and service['inventario'] in ('ausente', 'basico'):
        issues.append('Inventário sem suporte a OMCI estendido')
    if service['gal'] == 'ausente' and type(service['iw']) is int:
        issues.append('Interligação Ethernet sem perfil GAL')
    if service['sem_tag'] is False and service['vlans'] == []:
        issues.append('Serviço Ethernet vazio')
    vid = plan['acesso']['vlan']
    if vid is not None and ((vid == 0 and service['sem_tag'] is False) or
                            (vid and service['vlans'] is not None and vid not in service['vlans'])):
        issues.append('VLAN de acesso fora da concessão')
    return missing, issues


def check_omci(service, omci):
    """Match structural requirements. SET masks never establish attribute values."""
    trace, issues = check_sequence(omci)
    for key in ('inventario', 'tcont', 'ctp', 'gal', 'iw'):
        expected = service[key]
        if key in ('gal', 'iw') and expected == 'ausente':
            expected = None
        if omci[key] != expected:
            issues.append(f'OMCI · {key} diferente do perfil')
    summary = dict(pedidos=trace['pedidos'], leituras_mib=trace['leituras_mib'],
                   formato_ultima_alteracao=None)
    if issues:
        return summary, issues

    # A reset clears dynamic objects and the T-CONT assignment together.
    # A later SET can be a no-op. Its mask alone cannot prove a revision.
    configured = False
    formats = set()
    for row in trace['sequencia']:
        op, cls = row['operacao'], row['classe']
        if op == 'mib_reset':
            configured = False
            formats.clear()
        elif op == 'set':
            if cls == 262:
                configured = True
            if cls != 2:
                formats.add(row['formato'])
        elif op in ('create', 'delete'):
            formats = {row['formato']}
    if not configured:
        issues.append('OMCI · falta Set do T-CONT após o último reset')
    active = trace['sequencia'][-1]['classes_dinamicas']
    for cls, name in ((268, 'ctp'), (272, 'gal'), (266, 'iw')):
        if service[name] != 'ausente' and cls not in active:
            issues.append(f'OMCI · classe {cls} ausente ao final da sequência')
    if len(formats) == 1:
        summary['formato_ultima_alteracao'] = next(iter(formats))
        if service['omci'] not in formats:
            issues.append('OMCI · formato da última alteração diferente do perfil')
    elif len(formats) > 1:
        issues.append('OMCI · formato da última alteração depende do efeito do Set')
    return summary, issues


def compare_assignment(plan, actual):
    issues = []
    for key, value in plan['atribuicoes'].items():
        if value == 'dinamico':
            if key == 'alloc_id' and actual[key] < 256:
                issues.append('OLT · esperado Alloc-ID explícito')
        elif actual[key] != (actual['onu_id'] if value == 'onu_id' else value):
            issues.append(f'OLT · {key} fora do perfil')
    for key in ('tcont', 'fila_us', 'fila_ds', 'criptografado', 'sem_tag', 'vlans', 'omci'):
        if actual[key] != plan['servico'][key]:
            issues.append(f'OLT · {key} fora do perfil')
    return issues


def check_intervals(plan, crc, scheduler, record, changed=None):
    """Compare a single boot. A second plan applies from the first reconfiguration."""
    fields(record, ('formato', 'origem', 'crc32', 'limite_ns', 'leituras'))
    readings, limit = record['leituras'], record['limite_ns']
    ns = integer(1, 2**64 - 1)
    if (record['formato'] != 'servico-gem-v1' or record['crc32'] != crc or
            record['origem'] not in ('simulacao', 'bancada') or not ns(limit) or
            type(readings) is not list or not readings):
        raise ValueError('Série de serviço, imagem ou prazo inválido')
    missing, issues = inspect_plan(plan, crc)
    result = dict(etapa='serie_servico', origem=record['origem'], crc32=crc, ensaio_fisico=False,
                  ausentes=missing, divergencias=issues, intervalos=[])
    if changed is not None:
        absent, errors = inspect_plan(changed, crc)
        missing.extend('novo.' + k for k in absent)
        issues.extend('Novo perfil · ' + k for k in errors)
        if (changed['origem'] != plan['origem'] or changed['registro'] != plan['registro'] or
                any(changed['olt'][k] != plan['olt'][k] for k in ('fabricante', 'modelo', 'versao', 'porta'))):
            issues.append('Mudança de bancada ou registro entre perfis')
    if missing:
        return result
    if type(scheduler) is not dict or record['origem'] != plan['origem'] or scheduler.get('origem') != plan['origem']:
        raise ValueError('Origem do agendador, das leituras e do perfil deve coincidir')
    previous = None
    end = last_olt = 0
    for index, row in enumerate(readings, 1):
        fields(row, ('evento', 'retirada', 'olt', 'onu', 'motor'))
        event, retired, olt, onu = (row[k] for k in ('evento', 'retirada', 'olt', 'onu'))
        prefix = f'Leitura {index} · '
        if event not in (('inicial',) if index == 1 else ('reconfiguracao', 'novo_registro')):
            raise ValueError('Evento de serviço ausente ou fora de ordem')
        if event == 'reconfiguracao' and changed is not None:
            plan, changed = changed, None
        service = plan['servico']
        selection = queue_profile.select(scheduler, crc, service, plan['atribuicoes']['alloc_id'] == 'onu_id')
        fields(olt, ('inicio_ns', 'fim_ns', 'erro_ns', 'servico'))
        fields(onu, ('inicio_ns', 'fim_ns', 'antes', 'depois'))
        if (not integer(0, 2**64 - 1)(olt['erro_ns']) or
                any(not ns(t['inicio_ns']) or not ns(t['fim_ns']) or t['inicio_ns'] >= t['fim_ns']
                    for t in (olt, onu))):
            raise ValueError('Intervalo de observação inválido')
        if index == 1:
            if retired is not None:
                raise ValueError('Retirada sem concessão anterior')
        elif retired is None:
            missing.append(prefix + 'retirada')
        else:
            fields(retired, ('ns', 'onu'))
            if not ns(retired['ns']) or type(retired['onu']) is not str:
                raise ValueError('Registro de retirada inválido')
            if (not max(end, last_olt) < retired['ns'] < min(onu['inicio_ns'], olt['inicio_ns'] - olt['erro_ns'])
                    or retired['onu'] != 'binding=unavailable'):
                issues.append(prefix + 'Retirada do vínculo anterior sem confirmação')
        if end >= onu['inicio_ns']:
            issues.append(prefix + 'Intervalos da ONU sobrepostos ou fora de ordem')
        end = onu['fim_ns']
        last_olt = olt['fim_ns'] + olt['erro_ns']
        # Only the guaranteed stable portion of the OLT interval counts.
        if not (ns(olt['inicio_ns'] - olt['erro_ns']) and ns(last_olt) and
                olt['inicio_ns'] + olt['erro_ns'] <= onu['inicio_ns'] and
                end <= olt['fim_ns'] - olt['erro_ns']):
            issues.append(prefix + 'Janela da OLT insuficiente com a incerteza informada')
        if olt['servico'] is None:
            missing.append(prefix + 'olt.servico')
            expected = None
        else:
            expected = offline.normalize(olt['servico'], allow_unknown=True)
            if expected['criptografado'] is None:
                missing.append(prefix + 'olt.criptografado')
            issues.extend(prefix + msg for msg in compare_assignment(plan, expected))
        engine = None
        if row['motor'] is None:
            missing.append(prefix + 'motor')
        else:
            engine = gem_history.parse(row['motor'])
            if not onu['inicio_ns'] <= engine['start'] <= engine['end'] <= end:
                issues.append(prefix + 'Motor fora do intervalo de leitura da ONU')
        snapshots = []
        for side in ('antes', 'depois'):
            line = onu[side]
            if line in (None, 'binding=unavailable'):
                missing.append(prefix + 'onu.' + side)
            elif type(line) is not str or not line.isascii():
                raise ValueError('Leitura da ONU inválida')
            else:
                snapshots.append(offline.parse_binding(line.encode('ascii')))
        if len(snapshots) != 2:
            previous = None
            continue
        (session, observed), final = snapshots
        if final != snapshots[0]:
            issues.append(prefix + 'Vínculo mudou durante a leitura')
        if previous is not None:
            if session['generation'] <= previous['generation']:
                issues.append(prefix + 'Geração reutilizada ou anterior')
            if event == 'novo_registro':
                if session['epoch'] <= previous['epoch']:
                    issues.append(prefix + 'Novo registro sem nova sessão')
            elif session['epoch'] != previous['epoch'] or session['revision'] <= previous['revision']:
                issues.append(prefix + 'Reconfiguração sem avanço de revisão na mesma sessão')
        previous = session
        if expected is not None:
            issues.extend(prefix + msg for msg in offline.differences(expected, observed))
        if engine is not None:
            issues.extend(prefix + msg for msg in gem_history.compare(engine, session, observed, service, limit))
        result['intervalos'].append(dict(evento=event, sessao=session, rota=selection['rota'],
                                         duracao_motor_ns=None if engine is None else engine['end'] - engine['start']))
    if changed is not None:
        issues.append('Novo perfil sem evento de reconfiguração')
    return result


def check_targets(targets, row):
    """Use integer cross-products. Rounded output in Mbit/s cannot decide a threshold."""
    issues = []
    udp, tcp = row['udp'], row['tcp']
    if row['mtu_ipv4'] != targets['mtu_ip'] or row['ipv4_df_recusado'] != targets['mtu_ip'] + 1:
        issues.append('MTU IPv4 diferente da meta')
    if udp['p95_ns'] > targets['rtt_p95_max_us'] * 1000:
        issues.append('RTT p95 acima da meta')
    if udp['perdidos'] * 1000000 > targets['perda_max_ppm'] * udp['enviados']:
        issues.append('Perda de ecos UDP acima da meta')
    for side in ('subida', 'descida'):
        if tcp['bytes_por_sentido'] * 8000000 < targets[side + '_min_kbit_s'] * tcp[side + '_ns']:
            issues.append(f'Taxa TCP de {side} abaixo da meta')
    return issues


def check_traffic(plan, crc, session, onu, queues, wan, traffic, series):
    """Compare only the DHCP path covered by this exact queue cycle and binding."""
    if plan['origem'] != 'simulacao' or plan['acesso'] != {'metodo': 'dhcpv4', 'vlan': 600}:
        raise ValueError('A série virtual exige um perfil simulado com DHCPv4 na VLAN 600')
    try:
        history, problems = offline.compare_traffic(traffic, crc, series)
    except (OSError, RuntimeError, zipfile.BadZipFile, zlib.error) as exc:
        raise ValueError('Série de tráfego ilegível') from exc
    if problems or not history['serie_conferida']:
        raise ValueError('Tráfego sem correspondência com as quatro recuperações')
    paths = offline.traffic_report.decode(json.loads(traffic, object_pairs_hook=offline.unique))
    matches = [(row, path) for row, path in zip(history['rodadas'], paths, strict=True)
               if row['sessao'] == session and row['interface'] == 'pon0.600']
    if len(matches) != 1:
        raise ValueError('Falta uma única rodada de tráfego da mesma sessão, revisão e geração')
    row, path = matches[0]
    if (path['binding'].encode() != onu.rstrip(b'\r\n') or path['active'].encode() != wan.rstrip(b'\r\n')):
        raise ValueError('Tráfego de outro vínculo ou de outra interface WAN')
    queue_profile.verify_queue_window(queues, path['binding'], paths)
    udp, tcp = row['udp'], row['tcp']
    summary = dict(rodada=row['rodada'], consultas_dns=row['consultas_dns'], mtu_ip=row['mtu_ipv4'],
                   enviados=udp['enviados'], perdidos=udp['perdidos'], rtt_p95_ns=udp['p95_ns'],
                   bytes_tcp_por_sentido=tcp['bytes_por_sentido'], subida_ns=tcp['subida_ns'],
                   descida_ns=tcp['descida_ns'])
    return summary, check_targets(plan['metas'], row)


def check(plan, crc, *, omci=None, scheduler=None, olt=None, onu=None, queues=None, wan=None,
          traffic=None, series=None):
    missing, issues = inspect_plan(plan, crc)
    method = plan['registro']['metodo']
    result = dict(origem=plan['origem'], crc32=crc, ausentes=missing, divergencias=issues,
                  autenticacao_adicional={'somente_sn': False, 'sn_com_senha': True}.get(method),
                  etapa='ficha', ensaio_fisico=False)
    planning = omci is not None or scheduler is not None
    snapshot = any(v is not None for v in (olt, onu, queues, wan))
    if (traffic is None) != (series is None) or (traffic is not None and wan is None):
        raise ValueError('Para avaliar metas, use --trafego e --serie-qemu com a captura e --wan')
    if planning and (omci is None or scheduler is None):
        raise ValueError('Use --omci e --agendador juntos')
    if snapshot and (not planning or olt is None or onu is None or queues is None):
        raise ValueError('Uma captura exige --omci, --agendador, --olt, --onu e --filas')
    if not planning or missing:
        return result
    service = plan['servico']
    result['etapa'] = 'planejamento'
    result['omci'], problems = check_omci(service, omci)
    issues.extend(problems)
    try:
        choice = queue_profile.select(scheduler, crc, service, plan['atribuicoes']['alloc_id'] == 'onu_id')
    except ValueError as exc:
        issues.append(f'Agendador · {exc}')
        return result
    if scheduler['origem'] != plan['origem']:
        issues.append('Agendador · origem diferente do perfil')
    result['selecao'] = choice
    if not snapshot:
        return result

    # The OLT and ONU can agree with each other and still disagree with
    # the requested service. The captured offer must select the same row.
    result['etapa'] = 'captura'
    expected = offline.normalize(olt)
    session, observed = offline.parse_binding(onu)
    issues.extend(compare_assignment(plan, expected))
    issues.extend(offline.differences(expected, observed))
    cycle = queue_profile.check(scheduler, queues, crc, (session, observed))
    result['geracao'] = cycle['geracao']
    result['rota_observada'] = cycle['rota_ativa']
    if choice['rota'] != cycle['rota_ativa']:
        issues.append('Filas · a oferta escolheu outra rota do agendador')
    if wan is not None:
        status = offline.parse_wan(wan)
        if plan['acesso']['vlan'] != 600 or status['stale'] is None:
            issues.append('WAN · a comparação exige VLAN 600 e leitura v2')
        issues.extend(offline.wan_issues(status, session, observed))
    result['wan_fornecida'] = wan is not None
    if traffic is not None and not issues:
        result['etapa'] = 'trafego_virtual'
        result['trafego'], problems = check_traffic(plan, crc, session, onu, queues, wan, traffic, series)
        issues.extend(problems)
    return result


def from_guest(header, console):
    """Replay in memory. Never mix exports from two boots with similar counters."""
    import test_vm

    try:
        with redirect_stdout(StringIO()):
            trials, traffic, queues = test_vm.replay_guest(header, console.resolve(strict=True))
        series = BytesIO()
        test_vm.save_recoveries(series, trials)
        paths = offline.traffic_report.decode(json.loads(traffic, object_pairs_hook=offline.unique))
        first, = (p for p in paths if p['dhcp'] == 1)
        return dict(onu=first['binding'].encode('ascii'), wan=first['active'].encode('ascii'),
                    queues=json.loads(queues, object_pairs_hook=offline.unique),
                    traffic=traffic, series=series.getvalue())
    except (OSError, RuntimeError, ValueError, KeyError, StopIteration, IndexError,
            zipfile.BadZipFile, zlib.error) as exc:
        raise ValueError('Cabeçalho ou console do QEMU incompleto ou inconsistente') from exc


def main():
    parser = argparse.ArgumentParser(description='Comparar localmente o plano da OLT, OMCI e filas sem acessar a placa.')
    parser.add_argument('--perfil', type=Path, required=True, help='Ficha técnica da OLT sem identificadores ou segredos')
    for key in ('omci', 'agendador', 'olt', 'onu', 'filas', 'wan'):
        parser.add_argument('--' + key, type=Path)
    parser.add_argument('--trafego', type=Path, help='Tráfego do QEMU com a mesma concessão da WAN')
    parser.add_argument('--serie-qemu', type=Path, help='ZIP das quatro recuperações da mesma execução')
    parser.add_argument('--serie-servico', type=Path, help='Intervalos simultâneos da OLT, da ONU e do motor GEM')
    parser.add_argument('--perfil-apos', type=Path, help='Perfil esperado a partir da primeira reconfiguração')
    parser.add_argument('--captura-qemu', nargs=2, type=Path, metavar=('CABECALHO', 'CONSOLE'),
                        help='Reconstituir as leituras da primeira concessão a partir de um único console')
    args = parser.parse_args()
    try:
        def read(path, *, raw=False):
            if path is None:
                return None
            data = offline.read_local(path)
            if raw:
                return data
            document = json.loads(data, object_pairs_hook=offline.unique)
            if type(document) is not dict:
                raise ValueError('Documento JSON inválido')
            return document

        plan, omci, scheduler, olt = map(read, (args.perfil, args.omci, args.agendador, args.olt))
        if args.serie_servico:
            if not args.agendador or any((args.omci, args.olt, args.onu, args.filas, args.wan,
                                          args.trafego, args.serie_qemu, args.captura_qemu)):
                parser.error('Use --serie-servico com --perfil, --agendador e, se houver, --perfil-apos')
            result = check_intervals(plan, offline.report()['crc32'], scheduler,
                                     read(args.serie_servico), read(args.perfil_apos))
        elif args.perfil_apos:
            parser.error('--perfil-apos exige --serie-servico')
        elif args.captura_qemu:
            if any((args.onu, args.filas, args.wan, args.trafego, args.serie_qemu)):
                parser.error('Não combine --captura-qemu com exportações avulsas')
            if not (plan.get('origem') == 'simulacao' and omci and olt and
                    scheduler == queue_profile.load(queue_profile.GUEST)):
                parser.error('A captura exige um perfil simulado, OMCI, OLT e o agendador do convidado')
            evidence = from_guest(*args.captura_qemu)
        else:
            evidence = dict(onu=read(args.onu, raw=True), queues=read(args.filas),
                            wan=read(args.wan, raw=True), traffic=read(args.trafego, raw=True),
                            series=read(args.serie_qemu, raw=True))
        if not args.serie_servico:
            result = check(plan, offline.report()['crc32'], omci=omci, scheduler=scheduler,
                           olt=olt, **evidence)
        result['console_conferido'] = bool(args.captura_qemu)
    except (OSError, UnicodeError, json.JSONDecodeError, RecursionError):
        parser.error('Arquivo local ilegível ou JSON inválido')
    except (ValueError, RuntimeError) as exc:
        parser.error(str(exc))
    print(json.dumps(result, indent=2, ensure_ascii=False))
    return int(bool(result['ausentes'] or result['divergencias']))


if __name__ == '__main__':
    sys.exit(main())
