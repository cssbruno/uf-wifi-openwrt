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
FIELDS = {'omci_profile', 'inventory', 'tcont', 'ctp', 'gal', 'iw', 'requests'}
OPERATIONS = ('get', 'set', 'create', 'delete', 'mib_upload', 'mib_upload_next', 'mib_reset')


def word(value, low=0):
    if type(value) is not int or not low <= value <= 65535:
        raise ValueError('Invalid OMCI identifier')
    return value


def readable_mask(entity, inventory):
    minimal, _, widths = CLASSES[entity]
    if not inventory:
        return minimal
    return sum(0x8000 >> i for i, width in enumerate(widths) if width)


def check_profile(profile):
    if (type(profile) is not dict or set(profile) != FIELDS or profile['omci_profile'] != 'v1'
            or profile['inventory'] not in ('missing', 'basic', 'extended')
            or type(profile['requests']) is not list or not profile['requests']):
        raise ValueError('Invalid OMCI profile')
    inventory = profile['inventory'] != 'missing'
    instances = {2: (0,), 5: (256,), 7: (0, 1), 256: (0,), 257: (0,),
                 262: (word(profile['tcont']),), 263: (1,)}
    for key, entity in (('ctp', 268), ('gal', 272), ('iw', 266)):
        value = profile[key]
        instances[entity] = () if value is None else (word(value, int(entity != 268)),)
    issues = []
    if instances[266] and (not instances[268] or not instances[272]):
        issues.append('Ethernet interworking requires GEM CTP and GAL')
    masks = {}
    for i, row in enumerate(profile['requests'], 1):
        if (type(row) is not dict or set(row) != {'format', 'class', 'instance', 'operation', 'mask'}
                or row['format'] not in ('basic', 'extended') or row['operation'] not in OPERATIONS
                or type(row['mask']) is not str or not re.fullmatch('[0-9a-fA-F]{4}', row['mask'])):
            raise ValueError('Invalid OMCI request')
        entity, instance = word(row['class']), word(row['instance'])
        op, mask = row['operation'], int(row['mask'], 16)
        if bool(mask) != (op in ('get', 'set')):
            raise ValueError('Mask does not match the operation')
        prefix = f'Request {i} · class {entity} · '
        ext = row['format'] == 'extended'
        if ext and profile['inventory'] != 'extended':
            issues.append(prefix + 'Extended format unavailable')
        if entity not in CLASSES:
            issues.append(prefix + 'Class not implemented')
            continue
        if entity not in masks:
            masks[entity] = readable_mask(entity, inventory)
        readable = masks[entity]
        if not readable:
            issues.append(prefix + 'Board inventory required')
            continue
        if instance not in instances[entity]:
            issues.append(prefix + 'Instance outside the profile')
        if op in ('create', 'delete'):
            if entity not in (266, 268, 272):
                issues.append(prefix + 'Operation unavailable for the class')
        elif op.startswith('mib_'):
            if entity != 2:
                issues.append(prefix + 'MIB operations require class 2')
        else:
            _, writable, widths = CLASSES[entity]
            if not inventory and entity in (256, 257):
                writable = 0
            unsupported = mask & ~(readable if op == 'get' else writable)
            if unsupported:
                issues.append(prefix + f'Attributes do not match {op} · {unsupported:04x}')
            if op == 'get' and not ext:
                size = sum(n for j, n in enumerate(widths) if mask & (0x8000 >> j))
                if size > 25:
                    issues.append(prefix + 'Basic Get response exceeds 25 bytes of attributes')
    return {'inventory': profile['inventory'], 'requests': len(profile['requests'])}, issues


def upload_rows(profile, active, fmt):
    """Mirror uf_mib_rows at Upload, before any later object changes."""
    ext = fmt == 'extended'
    full = profile['inventory'] != 'missing'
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
    return [{'class': entity, 'instance': instance, 'mask': f'{mask:04x}'}
            for entity, instance, mask in rows]


def check_sequence(profile):
    """One new transaction per row, starting after OMCC setup with no dynamic MEs.

    Success assumes valid attribute values and owner acceptance. Never infer
    actual MIB sync or an allocation from a Set mask. A partial upload is
    explicitly reported and can be useful in a short trace.
    """
    result, issues = check_profile(profile)
    result.update(sequence=[], mib_readings=[])
    if issues:
        return result, issues
    active = set()
    upload = None
    frozen = []
    for number, row in enumerate(profile['requests'], 1):
        entity, op, fmt = row['class'], row['operation'], row['format']
        entry = dict(row, request=number)
        reason = None
        if op == 'mib_reset':
            active.clear()
            upload, frozen = None, []
        elif op == 'mib_upload':
            frozen = upload_rows(profile, active, fmt)
            upload = dict(request=number, format=fmt, lines=len(frozen), read_count=0)
            result['mib_readings'].append(upload)
            entry['lines'] = len(frozen)
        elif op == 'mib_upload_next':
            if upload is None:
                reason = 'The MIB upload was not started'
            elif upload['format'] != fmt:
                reason = 'Format differs from the start of the MIB upload'
            elif upload['read_count'] == len(frozen):
                reason = 'No further line in this MIB upload'
            else:
                entry['line'] = dict(frozen[upload['read_count']], index=upload['read_count'])
                upload['read_count'] += 1
        elif op == 'create':
            if entity in active:
                reason = 'Instance already created'
            elif entity == 266 and not {268, 272} <= active:
                reason = 'Create the GEM CTP and the GAL before the Ethernet interworking'
            else:
                active.add(entity)
        elif entity in (266, 268, 272):
            if entity not in active:
                reason = 'Instance not created yet or already deleted'
            elif op == 'delete':
                if entity in (268, 272) and 266 in active:
                    reason = 'Delete the Ethernet interworking before the entity it refers to'
                else:
                    active.remove(entity)
        if reason:
            issues.append(f'Request {number} · class {entity} · {reason}')
        entry.update(consistent=not reason, dynamic_classes=sorted(active))
        result['sequence'].append(entry)
    return result, issues
