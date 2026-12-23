"""Check a single scheduler observation or the lifetime of a reservation.

Only the kernel owns the live route table. These records cannot activate
hardware or supply configuration to an ONU.
"""
from bench_records import fields, header, hex_code


LIMITS = {
    'tcont': 65535, 'ctp': 65535, 'fila_us': 65535, 'fila_ds': 65535,
    'descritor_us': 65535, 'descritor_ds': 65535, 'sid_rx': 127, 'sid_tx': 127,
    'slot': 31, 'trafego': 31,
}
SESSION = {'epoch': (1 << 64) - 1, 'revision': (1 << 32) - 1, 'generation': (1 << 32) - 1}
ASSIGNMENT = {'onu_id': 253, 'alloc_id': 4095, 'gem': 4095}
REQUEST = ('ctp', 'descritor_us', 'descritor_ds', 'sid_rx', 'sid_tx')
PHASES = ('reserva', 'programacao', 'conferencia', 'publicacao', 'supervisao', 'parada')
IDLE = ('rx_ocioso', 'tx_ocioso')


def number(value, limit, low=0):
    if type(value) is not int or not low <= value <= limit:
        raise ValueError('Campo numérico inválido nas filas')


def check_sample(seen, session, service, slot, enabled, where, issues):
    for name, limit in SESSION.items():
        if seen[name] is not None:
            number(seen[name], limit, 1)
        if seen[name] != session[name]:
            issues.append(f'{where} · {name} ausente ou de outra sessão')
    for name, limit in LIMITS.items():
        if seen[name] is not None:
            number(seen[name], limit)
        else:
            issues.append(f'{where} · {name} sem confirmação')
    for name in ('rx_ativo', 'tx_ativo'):
        if seen[name] is not None and type(seen[name]) is not bool:
            raise ValueError('Estado de fila inválido')
        if seen[name] is not enabled:
            state = 'aberto' if enabled else 'fechado'
            issues.append(f'{where} · {name} sem confirmação do sentido {state}')
    for name in ('tcont', 'fila_us', 'fila_ds'):
        if seen[name] != service[name]:
            issues.append(f'{where} · {name} diferente do vínculo OMCI')
    if (seen['slot'] is not None and
            (seen['slot'] == slot) != (service['alloc_id'] == service['onu_id'])):
        issues.append(f'{where} · Slot de gerenciamento incompatível com o Alloc-ID')


def check_cycle(record, session, service, result, issues):
    # Select using the request and binding alone. An observation of a
    # different, otherwise legal SID pair must not choose its own route.
    offer = record['oferta']
    fields(offer, (*SESSION, *ASSIGNMENT, *REQUEST))
    for name, limit in {**SESSION, **ASSIGNMENT, **{k: LIMITS[k] for k in REQUEST}}.items():
        if offer[name] is None:
            issues.append(f'Oferta · {name} sem confirmação')
            continue
        number(offer[name], limit, int(name in SESSION))
        if name not in REQUEST and offer[name] != (session if name in SESSION else service)[name]:
            issues.append(f'Oferta · {name} diferente do vínculo')
    keys = ('tcont', 'fila_us', 'fila_ds', 'sem_tag', 'vlans')
    matches = [i for i, row in enumerate(record['rotas'], 1)
               if all(row[k] == offer[k] for k in REQUEST) and all(row[k] == service[k] for k in keys)]
    route = None
    if len(matches) == 1:
        route = record['rotas'][matches[0] - 1]
    else:
        issues.append('Oferta · Sem uma rota única para as duas direções e as VLANs')

    samples = record['leituras']
    if type(samples) is not list:
        raise ValueError('Lista de leituras ausente')
    previous = None
    phases = []
    idle = IDLE if record['formato'] == 'v3' else ()
    for i, seen in enumerate(samples, 1):
        fields(seen, ('fase', 'ns', *SESSION, *LIMITS, 'rx_ativo', 'tx_ativo', *idle))
        phase = seen['fase']
        if phase not in PHASES:
            raise ValueError('Fase de fila inválida')
        phases.append(phase)
        where = f'Filas · {i} · {phase}'
        stamp = seen['ns']
        if stamp is None:
            issues.append(f'{where} · Instante ausente')
        else:
            number(stamp, (1 << 64) - 1)
            if previous is not None and stamp <= previous:
                issues.append(f'{where} · Instante repetido ou fora de ordem')
            previous = stamp
        live = phase in ('publicacao', 'supervisao')
        check_sample(seen, session, service, record['slot_omcc'], live, where, issues)
        for name in idle:
            if seen[name] is None:
                issues.append(f'{where} · {name} sem confirmação')
            elif type(seen[name]) is not bool:
                raise ValueError('Indicador de atividade de fila inválido')
            elif not live and not seen[name]:
                issues.append(f'{where} · {name} indica trabalho pendente com admissão fechada')
        if route is not None:
            for name in (*REQUEST, 'slot', 'trafego'):
                if seen[name] != route[name]:
                    issues.append(f'{where} · {name} diferente da rota solicitada')
    audits = phases.count('supervisao')
    if not audits or phases != [*PHASES[:4], *(['supervisao'] * audits), 'parada']:
        issues.append('Filas · Ciclo incompleto ou fases fora de ordem')
    result.update(leituras=len(samples), supervisoes=audits, ciclo_conferido=not issues,
                  drenagem_conferida=bool(idle) and not issues)
    if not issues:
        result['rota'] = matches[0]


def check_queues(record, crc, session, service):
    common = ('crc32', 'sid_omcc', 'slot_omcc', 'rotas')
    cycle = type(record) is dict and record.get('formato') in ('v2', 'v3')
    if cycle:
        fields(record, ('origem', 'formato', *common, 'oferta', 'leituras'))
        if record['origem'] not in ('simulacao', 'bancada'):
            raise ValueError('Origem inválida')
    else:
        header(record, (*common, 'leitura'))
    hex_code(record['crc32'], 8)
    number(record['sid_omcc'], 127)
    number(record['slot_omcc'], 31)
    routes = record['rotas']
    if type(routes) is not list or not routes:
        raise ValueError('Lista de rotas ausente')
    result = {'origem': record['origem'], 'rotas': len(routes), 'rota': None}
    issues = []
    if record['crc32'] != crc:
        issues.append('Filas · Imagem de RAM diferente ou ausente')
    keys = set()
    for index, route in enumerate(routes, 1):
        fields(route, (*LIMITS, 'sem_tag', 'vlans'))
        for name, limit in LIMITS.items():
            number(route[name], limit)
        vids = route['vlans']
        if (type(route['sem_tag']) is not bool or type(vids) is not list or
                any(type(v) is not int or not 1 <= v <= 4094 for v in vids)):
            raise ValueError('VLAN inválida nas filas')
        if (not (route['sem_tag'] or vids) or len(vids) > 17 or
                vids != sorted(set(vids)) or any(v >= 4084 for v in vids)):
            issues.append(f'Rota {index} · Lista de VLANs incompatível com o driver')
        if route['tcont'] != service['tcont']:
            issues.append(f'Rota {index} · T-CONT diferente do vínculo')
        if route['trafego'] not in (2, 3, 18, 19):
            issues.append(f'Rota {index} · Tipo de tráfego fora do caminho de dados')
        if record['sid_omcc'] in (route['sid_rx'], route['sid_tx']):
            issues.append(f'Rota {index} · Fluxo reservado ao gerenciamento')
        # The decoder and slot are outputs. They cannot disambiguate two
        # otherwise identical inputs to the kernel's uf_queue_select().
        key = tuple(route[k] for k in LIMITS if k not in ('slot', 'trafego'))
        key += (route['sem_tag'], tuple(vids))
        if key in keys:
            issues.append(f'Rota {index} · Seleção ambígua')
        keys.add(key)

    if cycle:
        check_cycle(record, session, service, result, issues)
        return result, issues
    seen = record['leitura']
    if seen is None:
        return result, issues + ['Filas · Leitura independente ausente']
    fields(seen, (*SESSION, *LIMITS, 'rx_ativo', 'tx_ativo'))
    check_sample(seen, session, service, record['slot_omcc'], True, 'Filas', issues)
    matches = [i for i, row in enumerate(routes, 1)
               if all(row[k] == seen[k] for k in LIMITS)
               and all(row[k] == service[k] for k in ('vlans', 'sem_tag'))]
    if len(matches) != 1:
        issues.append('Filas · Sem uma rota única para as duas direções e as VLANs')
    if not issues:
        result['rota'] = matches[0]
    return result, issues
