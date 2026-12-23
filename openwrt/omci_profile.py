"""Structural comparison of OMCI requirements with the single-service driver.

Only identifiers, masks and operation names are accepted. The optional
sequence analysis checks dependencies without guessing attribute values.
"""
import re


# Per class: readable mask without inventory, SET mask, lengths in bytes
# (bit 15 first, zeros are gaps). The host tests check both GET masks
# and each width against the compiled driver.
CLASSES = {
    2:   (0x8000, 0x8000, (1,)),
    5:   (0,      0x4000, (1, 1)),
    7:   (0,      0,      (14, 1, 1, 1)),
    256: (0xa000, 0x0600, (4, 14, 8, 1, 0, 1, 1)),
    257: (0xc000, 0x0800, (20, 1, 0, 1, 1, 2, 1, 1)),
    262: (0xe000, 0x8000, (2, 1, 1)),
    263: (0,      0x2600, (1, 2, 2, 1, 1, 1, 1)),
    266: (0xf300, 0xf300, (2, 1, 2, 2, 0, 0, 2, 1)),
    268: (0xfa80, 0xfa80, (2, 2, 1, 2, 2, 0, 2, 0, 2)),
    272: (0x8000, 0x8000, (2,)),
}
FIELDS = {'perfil_omci', 'inventario', 'tcont', 'ctp', 'gal', 'iw', 'solicitacoes'}
OPERATIONS = ('get', 'set', 'create', 'delete', 'mib_upload', 'mib_upload_next', 'mib_reset')


def word(value, low=0):
    if type(value) is not int or not low <= value <= 65535:
        raise ValueError('Identificador OMCI inválido')
    return value


def readable_mask(entity, inventory):
    minimal, _, widths = CLASSES[entity]
    if not inventory:
        return minimal
    return sum(0x8000 >> i for i, width in enumerate(widths) if width)


def check_profile(profile):
    if (type(profile) is not dict or set(profile) != FIELDS or profile['perfil_omci'] != 'v1'
            or profile['inventario'] not in ('ausente', 'basico', 'estendido')
            or type(profile['solicitacoes']) is not list or not profile['solicitacoes']):
        raise ValueError('Perfil OMCI inválido')
    inventory = profile['inventario'] != 'ausente'
    instances = {2: (0,), 5: (256,), 7: (0, 1), 256: (0,), 257: (0,),
                 262: (word(profile['tcont']),), 263: (1,)}
    for key, entity in (('ctp', 268), ('gal', 272), ('iw', 266)):
        value = profile[key]
        instances[entity] = () if value is None else (word(value, int(entity != 268)),)
    issues = []
    if instances[266] and (not instances[268] or not instances[272]):
        issues.append('A interligação Ethernet requer GEM CTP e GAL')
    for i, row in enumerate(profile['solicitacoes'], 1):
        if (type(row) is not dict or set(row) != {'formato', 'classe', 'instancia', 'operacao', 'mascara'}
                or row['formato'] not in ('basico', 'estendido') or row['operacao'] not in OPERATIONS
                or type(row['mascara']) is not str or not re.fullmatch('[0-9a-fA-F]{4}', row['mascara'])):
            raise ValueError('Requisito OMCI inválido')
        entity, instance = word(row['classe']), word(row['instancia'])
        op, mask = row['operacao'], int(row['mascara'], 16)
        if bool(mask) != (op in ('get', 'set')):
            raise ValueError('Máscara incompatível com a operação')
        prefix = f'Pedido {i} · classe {entity} · '
        ext = row['formato'] == 'estendido'
        if ext and profile['inventario'] != 'estendido':
            issues.append(prefix + 'Formato estendido indisponível')
        if entity not in CLASSES:
            issues.append(prefix + 'Classe sem implementação')
            continue
        readable = readable_mask(entity, inventory)
        if not readable:
            issues.append(prefix + 'Inventário da placa necessário')
            continue
        if instance not in instances[entity]:
            issues.append(prefix + 'Instância fora do perfil')
        if op in ('create', 'delete'):
            if entity not in (266, 268, 272):
                issues.append(prefix + 'Operação indisponível para a classe')
        elif op.startswith('mib_'):
            if entity != 2:
                issues.append(prefix + 'Operação de MIB exige classe 2')
        else:
            _, writable, widths = CLASSES[entity]
            if not inventory and entity in (256, 257):
                writable = 0
            unsupported = mask & ~(readable if op == 'get' else writable)
            if unsupported:
                issues.append(prefix + f'Atributos incompatíveis com {op} · {unsupported:04x}')
            size = sum(n for j, n in enumerate(widths) if mask & (0x8000 >> j))
            if op == 'get' and not ext and size > 25:
                issues.append(prefix + 'Resposta Get básica excede 25 bytes de atributos')
    return {'inventario': profile['inventario'], 'pedidos': len(profile['solicitacoes'])}, issues


def upload_rows(profile, active, fmt):
    """Mirror uf_mib_rows at Upload, before any later object changes."""
    ext = fmt == 'estendido'
    full = profile['inventario'] != 'ausente'
    rows = [(2, 0, 0x8000), (256, 0, 0xf600 if ext and full else 0xa000),
            (257, 0, 0xdf00 if ext and full else 0xc000), (262, profile['tcont'], 0xe000)]
    if 268 in active:
        rows.append((268, profile['ctp'], 0xfa80))
    if full:
        rows.extend(((5, 256, 0xc000), (7, 0, 0xf000), (7, 1, 0xf000), (263, 1, 0xfe00)))
        if not ext:
            rows.extend(((256, 0, 0x5600), (257, 0, 0x1f00)))
    if 272 in active:
        rows.append((272, profile['gal'], 0x8000))
    if 266 in active:
        rows.append((266, profile['iw'], 0xf300))
    return [dict(classe=entity, instancia=instance, mascara=f'{mask:04x}')
            for entity, instance, mask in rows]


def check_sequence(profile):
    """One new transaction per row, starting after OMCC setup with no dynamic MEs.

    Success assumes valid attribute values and owner acceptance. Never infer
    actual MIB sync or an allocation from a Set mask. A partial upload is
    explicitly reported and can be useful in a short trace.
    """
    result, issues = check_profile(profile)
    result.update(sequencia=[], leituras_mib=[])
    if issues:
        return result, issues
    active = set()
    upload = None
    frozen = []
    for number, row in enumerate(profile['solicitacoes'], 1):
        entity, op, fmt = row['classe'], row['operacao'], row['formato']
        entry = dict(row, pedido=number)
        reason = None
        if op == 'mib_reset':
            active.clear()
            upload, frozen = None, []
        elif op == 'mib_upload':
            frozen = upload_rows(profile, active, fmt)
            upload = dict(pedido=number, formato=fmt, linhas=len(frozen), lidas=0)
            result['leituras_mib'].append(upload)
            entry['linhas'] = len(frozen)
        elif op == 'mib_upload_next':
            if upload is None:
                reason = 'Falta iniciar a leitura da MIB'
            elif upload['formato'] != fmt:
                reason = 'Formato diferente do início da leitura da MIB'
            elif upload['lidas'] == len(frozen):
                reason = 'Não há outra linha nesta leitura da MIB'
            else:
                entry['linha'] = dict(frozen[upload['lidas']], indice=upload['lidas'])
                upload['lidas'] += 1
        elif op == 'create':
            if entity in active:
                reason = 'Instância já criada'
            elif entity == 266 and not {268, 272} <= active:
                reason = 'Criar o GEM CTP e o GAL antes da interligação Ethernet'
            else:
                active.add(entity)
        elif entity in (266, 268, 272):
            if entity not in active:
                reason = 'Instância ainda não criada ou já removida'
            elif op == 'delete':
                if entity in (268, 272) and 266 in active:
                    reason = 'Remover a interligação Ethernet antes da entidade referenciada'
                else:
                    active.remove(entity)
        if reason:
            issues.append(f'Pedido {number} · classe {entity} · {reason}')
        entry.update(coerente=not reason, classes_dinamicas=sorted(active))
        result['sequencia'].append(entry)
    return result, issues
