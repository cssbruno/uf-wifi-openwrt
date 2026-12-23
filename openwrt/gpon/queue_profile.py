"""Read-only cross-check of scheduler selectors, a queue cycle and its binding."""
import argparse
import json
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import offline
from bench_records import fields, header
from queue_routes import LIMITS, number

SELECTORS = {'local_us': 31, 'seletor_ds': 3, 'repouso_us': 127, 'repouso_ds': 3}
KEY = tuple(k for k in LIMITS if k not in ('slot', 'trafego'))
GUEST = HERE/'vm/queue-profile.json'


def load(path):
    return json.loads(offline.read_local(path), object_pairs_hook=offline.unique)


def route_key(row):
    return (*(row[k] for k in KEY), row['sem_tag'], tuple(row['vlans']))


def validate_table(profile, crc, tcont):
    """Check every selector and route before a queue cycle is available."""
    header(profile, ('crc32', 'sid_omcc', 'slot_omcc', 'rotas'))
    if not isinstance(crc, str) or not re.fullmatch('[0-9a-f]{8}', crc) or profile['crc32'] != crc:
        raise ValueError('Imagem de RAM divergente')
    number(profile['sid_omcc'], 127)
    number(profile['slot_omcc'], 31)
    number(tcont, 65535)
    routes = profile['rotas']
    if type(routes) is not list or not routes:
        raise ValueError('Tabela de seletores vazia')
    upstream, downstream, slots = {}, {}, {}
    seen = set()
    selected = []
    for i, p in enumerate(routes, 1):
        fields(p, (*LIMITS, 'sem_tag', 'vlans', *SELECTORS))
        for key, limit in {**LIMITS, **SELECTORS}.items():
            number(p[key], limit)
        vids = p['vlans']
        if (type(p['sem_tag']) is not bool or type(vids) is not list or
                not (p['sem_tag'] or vids) or len(vids) > 17 or
                any(type(v) is not int or not 1 <= v <= 4083 for v in vids) or
                vids != sorted(set(vids))):
            raise ValueError(f'Concessão Ethernet inválida na rota {i}')
        if (p['tcont'] != tcont or p['trafego'] not in (2, 3, 18, 19) or
                profile['sid_omcc'] in (p['sid_rx'], p['sid_tx'])):
            raise ValueError(f'T-CONT, tráfego ou SID incompatível na rota {i}')
        key = route_key(p)
        if key in seen:
            raise ValueError(f'Seleção ambígua na rota {i}')
        seen.add(key)
        queue = 32 * (p['slot'] // 8) + p['local_us']
        if queue == 127:
            raise ValueError(f'Fila especial 127 na rota {i}')
        if slots.setdefault(queue, p['slot']) != p['slot']:
            raise ValueError(f'Fila de subida atribuída a dois T-CONT na rota {i}')
        if (upstream.setdefault(p['sid_tx'], p['repouso_us']) != p['repouso_us'] or
                downstream.setdefault(p['sid_rx'], p['repouso_ds']) != p['repouso_ds']):
            raise ValueError(f'Repouso incompatível entre rotas no par {i}')
        selected.append(dict(rota=i, fila_fisica_us=queue, seletor_ds=p['seletor_ds']))
    return selected


def select(profile, crc, request, implicit):
    """The offer supplies the key. Slot and traffic type are outputs of selection."""
    selected = validate_table(profile, crc, request['tcont'])
    wanted = route_key(request)
    for index, route in enumerate(profile['rotas']):
        if route_key(route) == wanted:
            if (route['slot'] == profile['slot_omcc']) != implicit:
                raise ValueError('Slot do OMCC incompatível com a regra de Alloc-ID')
            return dict(selected[index], slot=route['slot'], trafego=route['trafego'])
    raise ValueError('Nenhuma rota para a combinação solicitada de filas, SIDs e VLANs')


def check(profile, record, crc, binding):
    """Require the same full, ordered route table, including unused entries."""
    selected = validate_table(profile, crc, binding[1]['tcont'])
    if type(record) is not dict or record.get('formato') != 'v3':
        raise ValueError('Falta o ciclo de filas v3')
    cycle, issues = offline.check_queues(record, crc, *binding)
    if issues or not cycle['drenagem_conferida'] or binding[1]['estado'] != 5:
        raise ValueError('Ciclo ou vínculo em O5 sem confirmação')
    if any(profile[k] != record[k] for k in ('origem', 'sid_omcc', 'slot_omcc')):
        raise ValueError('Origem ou reserva do gerenciamento divergente')
    if len(selected) != cycle['rotas']:
        raise ValueError('Número incorreto de pares de seletores')
    for i, (p, route) in enumerate(zip(profile['rotas'], record['rotas'], strict=True), 1):
        if any(p[key] != val for key, val in route.items()):
            raise ValueError(f'Rota {i} diferente da tabela de filas')
    return dict(crc32=crc, origem=profile['origem'], geracao=binding[0]['generation'],
                rota_ativa=cycle['rota'], seletores=selected, ensaio_fisico=False)


def verify_queue_window(trace, binding, paths):
    """All three paths of the first grant share the guest monotonic clock."""
    rows = trace['leituras']
    if len(rows) != 6 or len(paths) < 4:
        raise ValueError('Filas · captura incompleta')
    opened, stopped = rows[3]['ns'], rows[5]['ns']
    for path in paths[:3]:
        if (path['binding'] != binding or not opened < path['ready'] < stopped or not path['dns']
                or any(not path['ready'] < stamp < stopped for stamp, _ in path['dns'])):
            raise ValueError('Filas · tráfego fora do intervalo da primeira concessão')
    if paths[3]['binding'] == binding or stopped >= paths[3]['ready']:
        raise ValueError('Filas · parada posterior à troca de concessão')


def main():
    parser = argparse.ArgumentParser(description='Conferir arquivos locais de filas sem acessar a placa.')
    for key in ('perfil', 'filas', 'onu'):
        parser.add_argument('--' + key, required=True, type=Path)
    parser.add_argument('--crc32', help='CRC esperado. Por padrão, conferir a imagem de RAM local.')
    args = parser.parse_args()
    try:
        crc = offline.report()['crc32'] if args.crc32 is None else args.crc32
        result = check(load(args.perfil), load(args.filas), crc,
                       offline.parse_binding(offline.read_local(args.onu)))
    except (OSError, ValueError, RecursionError, RuntimeError) as exc:
        parser.error(str(exc))
    print(json.dumps(result, indent=2, ensure_ascii=False))


if __name__ == '__main__':
    main()
