"""Structural comparison of OMCI requirements with the common and router profiles.

The optional sequence analysis checks dependencies and predicts the
capability tables from the profile without reading any frame payloads.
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
# Subscriber ME definitions: readable, set-by-create, writable and wire
# widths. Some optional fields are consumed on input without being stored.
BRIDGE = {
    11:  (0xfb80, 0, 0xb980, (1, 1, 1, 1, 1, 1, 1, 2, 1, 2, 1, 1, 1, 1, 1)),
    45:  (0xff00, 0xffc0, 0xff00, (1, 1, 1, 2, 2, 2, 2, 1, 1, 4)),
    47:  (0xff80, 0xff8c, 0xff80, (2, 1, 1, 2, 2, 2, 1, 1, 1, 6, 2, 2, 1, 2)),
    84:  (0xe000, 0xe000, 0xe000, (24, 1, 1)),
    130: (0xfff8, 0xffd8, 0xfff8, (2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 24, 1, 1)),
    131: (0xe000, 0, 0xe000, (4, 20, 14, 14)),
    171: (0xfe00, 0x8280, 0xbe00, (1, 2, 2, 2, 1, 16, 2, 24, 1, 28)),
    264: (0xc000, 0, 0xc000, (2, 1, 1, 2, 2)),
    277: (0xe7f0, 0, 0x27f0, (1, 2, 2, 2, 2, 4, 2, 1, 2, 4, 2, 2, 8, 2, 1, 1)),
    329: (0x8800, 0, 0x8000, (1, 1, 25, 2, 2)),
}
ROUTER = {
    5:   (0xe180, 0, 0x6180, (1, 1, 1, 20, 20, 1, 1, 1, 1)),
    6:   (0xf738, 0, 0x0500, (1, 1, 8, 14, 4, 1, 1, 1, 20, 1, 1, 1, 1, 4)),
    280: (0xff00, 0xff00, 0xff00, (4, 4, 4, 4, 1, 1, 1, 1)),
    281: (0xfb00, 0xf300, 0xf300, (2, 1, 2, 2, 1, 1, 2, 1, 12, 24)),
    309: (0xfc7f, 0xfc7f, 0xfc7f, (1, 1, 1, 2, 1, 4, 24, 24, 10, 1, 4, 4, 4, 4, 1, 3)),
    310: (0xf800, 0xf800, 0xf800, (1, 2, 2, 4, 1, 22, 22)),
    311: (0xf000, 0x8000, 0x8000, (1, 4, 4, 4, 24, 58)),
}
PATH = {266, 268, 272}
PM = {
    273: (0xfe00, 0xfe00, (4,) * 7),
    274: (0xfe00, 0xfe00, (4,) * 7),
    312: (0xfe00, 0x4000, (1, 2, 4, 4, 4, 4, 2)),
    321: (0xffff, 0x4000, (1, 2) + (4,) * 14),
    322: (0xffff, 0x4000, (1, 2) + (4,) * 14),
    341: (0xfc00, 0x4000, (1, 2, 4, 4, 8, 8)),
}
SOURCES = {312: 'fec_pm', 321: 'downstream_pm', 322: 'upstream_pm', 341: 'gem_pm'}
SLOTS = (45, 47, 47, 84, 130, 171)
FIELDS = {'omci_profile', 'inventory', 'tcont', 'ctp', 'gal', 'iw', 'requests'}
REQUEST = {'format', 'class', 'instance', 'operation', 'mask'}
MIB = ('mib_upload', 'mib_upload_next', 'mib_reset')
ALARMS = ('get_all_alarms', 'get_all_alarms_next')
SNAPSHOT_MS = 60000
VLAN_ROWS = 12
VLAN_ROW_BYTES = 16
PM_PERIOD_MS = 900000
IMAGE = ('start_software_download', 'download_section', 'end_software_download',
         'activate_software', 'commit_software')
ANI_POWER = {'ani_rx_power': 0x0070, 'ani_tx_power': 0x0007}
ANI_ARC = 0x0180
CAPABILITIES = {*SOURCES.values(), 'software_download', 'activate_software', 'commit_software', 'reboot',
                'ani_test', *ANI_POWER}
OPERATIONS = ('get', 'set', 'create', 'delete', 'synchronize_time', 'get_next',
              'get_current_data', 'set_table', 'test', 'reboot', *MIB, *ALARMS, *IMAGE)


def word(value):
    if type(value) is not int or not 0 <= value <= 65535:
        raise ValueError('Invalid OMCI identifier')
    return value


def readable_mask(entity, inventory, capabilities=()):
    minimal, _, widths = CLASSES[entity]
    if not inventory:
        return minimal
    mask = sum(0x8000 >> i for i, width in enumerate(widths) if width)
    if entity == 263:
        power = sum(bits for name, bits in ANI_POWER.items() if name in capabilities)
        if power:
            mask |= ANI_ARC | power
    return mask


def upstream_tconts(sub, tconts):
    """ME 277 related ports, in upstream inventory order. IDs alone are not ports."""
    queues = [q for q in sub['queues'] if q & 0x8000]
    if 'queue_tconts' not in sub:
        # An older inventory without related ports is still usable for MIB
        # comparisons. Only a single T-CONT makes the association unambiguous.
        return dict.fromkeys(queues, tconts.start) if len(tconts) == 1 else {}
    ports = sub['queue_tconts']
    if ports == 'uf-wifi':
        # Explicitly selected distribution in uf_fiber_inventory().
        ports = [0x8001 + (q - 0x8000) // 8 for q in queues]
    if (type(ports) is not list or len(ports) != len(queues) or
            any(word(port) not in tconts for port in ports)):
        raise ValueError('Invalid upstream queue T-CONT assignment')
    return dict(zip(queues, ports, strict=True))


def inventory_ids(profile):
    first = word(profile['tcont'])
    fixed = {2: (0,), 5: (256,), 7: (0, 1), 256: (0,), 257: (0,), 263: (1,), 287: (0,)}
    count = 0
    if 'subscriber' in profile:
        sub = profile['subscriber']
        if (type(sub) is not dict or set(sub) - {'router', 'queue_tconts'} != {'ethernet', 'veip', 'tconts', 'queues'}
                or type(sub.get('router', True)) is not bool
                or profile['inventory'] == 'missing'):
            raise ValueError('Invalid subscriber inventory')
        ethernet, veip = word(sub['ethernet']), word(sub['veip'])
        count, queues = word(sub['tconts']), sub['queues']
        ports = tuple(i for i in (ethernet, veip) if i)
        if (ethernet == veip or any(i == 65535 or not i & 255 for i in ports)
                or count > 8 or type(queues) is not list or not 1 <= len(queues) <= 128
                or len({word(i) for i in queues}) != len(queues)
                or not any(i & 0x8000 for i in queues)):
            raise ValueError('Invalid subscriber ports, queues or T-CONT count')
        fixed.update({131: (0,), 264: ports, 11: (ethernet,) if ethernet else (),
                      329: (veip,) if veip else (), 277: tuple(queues)})
        if count:
            fixed[263] = (0x8001,)
        if count and sub.get('router', True):
            slots = tuple(0x100 | (i >> 8) for i in (*ports, 0x8001) if i >> 8)
            if len(set(slots)) != len(slots):
                raise ValueError('Duplicate subscriber slot')
            fixed.update({5: slots, 6: slots})
    end = first + max(count, 1)
    if end > 65535:
        raise ValueError('Invalid T-CONT range')
    fixed[262] = range(first, end)
    if 'subscriber' in profile:
        upstream_tconts(sub, fixed[262])
    return fixed


def check_request_fields(row, multi, primary):
    """Accept timing, sequence metadata and pointers without frame payloads."""
    elapsed = row.get('elapsed_ms', 0)
    if type(elapsed) is not int or not 0 <= elapsed <= 0xffffffff:
        raise ValueError('Invalid OMCI elapsed time')
    extra = set(row) - REQUEST - {'elapsed_ms'}
    entity, op = row['class'], row['operation']
    allowed = set()
    if entity == 256 and op == 'synchronize_time':
        allowed = {'pm_offset_s'}
        if word(row.get('pm_offset_s', 0)) >= PM_PERIOD_MS // 1000:
            raise ValueError('Invalid PM quarter-hour offset')
    if entity == 2 and op == 'get_all_alarms':
        allowed = {'alarm_mode', 'alarm_count', 'ani_arc'}
        if row.get('alarm_mode', 0) not in (0, 1):
            raise ValueError('Invalid alarm retrieval mode')
        if row.get('ani_arc', 0) not in (0, 1):
            raise ValueError('Invalid ANI-G reporting control')
    if entity == 171 and op == 'get' and int(row['mask'], 16) & 0x0400:
        allowed = {'table_rows'}
        if word(row.get('table_rows', 0)) > VLAN_ROWS:
            raise ValueError('Invalid VLAN operation table length')
    if (entity in (171, 287) and op == 'get_next') or (entity == 2 and op == 'get_all_alarms_next'):
        allowed = {'sequence'}
        if op == 'get_all_alarms_next':
            allowed |= {'alarm_class', 'alarm_instance'}
            if ('alarm_class' in row) != ('alarm_instance' in row):
                raise ValueError('Incomplete alarm record identifier')
    if multi and entity == 268 and (op == 'create' or op == 'set' and int(row['mask'], 16) & 0x2000):
        allowed = {'direction'}
        if 'direction' in row and row['direction'] not in ('bidirectional', 'downstream'):
            raise ValueError('Invalid GEM direction')
    if multi and entity in (266, 281) and op in ('create', 'set'):
        mask = 0xffff if op == 'create' else int(row['mask'], 16)
        allowed = {name for name, bit in (('ctp', 0x8000), ('gal', 0x0200)) if mask & bit}
        defaults = op == 'create' and entity == 266 and row['instance'] == primary
        if not defaults and extra != allowed:
            raise ValueError('Missing interworking pointers')
    if not extra <= allowed:
        raise ValueError('Invalid OMCI request')
    for name in extra - {'direction'}:
        if name == 'gal' and row[name] is None and entity == 266 and op == 'create':
            continue  # Downstream broadcast has no GAL association.
        word(row[name])


def subscriber_classes(profile):
    sub = profile.get('subscriber')
    if not sub:
        return {}
    classes = BRIDGE.copy()
    if not sub['ethernet']:
        del classes[11]
    if not sub['veip']:
        del classes[329]
    if sub['tconts']:
        classes.update(ROUTER if sub.get('router', True) else {281: ROUTER[281]})
    return classes


def performance_classes(profile):
    caps = profile.get('capabilities', ())
    monitors = {cls for cls, cap in SOURCES.items() if cap in caps}
    if 'subscriber' not in profile:
        monitors.difference_update((321, 322))
    return monitors | {273, 274} if monitors else set()


def omci_catalog(profile):
    """G.988 9.12.8. Include creatable classes even before the first Create."""
    caps = set(profile.get('capabilities', ()))
    pm = performance_classes(profile)
    classes = set(CLASSES) | {287} | set(subscriber_classes(profile)) | pm
    messages = {4, 6, 8, 9, 11, 12, 13, 14, 15, 18, 24, 26, 27}
    if caps.intersection(ANI_POWER):
        messages.update((16, 17))
    if pm.intersection((312, 321, 322)):
        messages.add(16)
    if 'software_download' in caps:
        messages.update((19, 20, 21))
    for name, mt in (('activate_software', 22), ('commit_software', 23), ('reboot', 25)):
        if name in caps:
            messages.add(mt)
    if pm:
        messages.add(28)
    if 'subscriber' in profile and profile['inventory'] == 'extended':
        messages.add(29)
    return dict(classes=sorted(classes), messages=sorted(messages))


def check_profile(profile):
    if (type(profile) is not dict or set(profile) - {'capabilities'} not in (FIELDS, FIELDS | {'subscriber'})
            or profile['omci_profile'] != 'v1' or profile['inventory'] not in ('missing', 'basic', 'extended')
            or type(profile['requests']) is not list or not profile['requests']):
        raise ValueError('Invalid OMCI profile')
    inventory = profile['inventory'] != 'missing'
    caps = profile.get('capabilities', [])
    if (type(caps) is not list or any(type(c) is not str or c not in CAPABILITIES for c in caps)
            or len(caps) != len(set(caps)) or caps and not inventory):
        raise ValueError('Invalid OMCI owner capabilities')
    instances = inventory_ids(profile)
    multi = bool(profile.get('subscriber', {}).get('tconts'))
    router = 6 in instances
    classes = subscriber_classes(profile)
    for key, entity in (('ctp', 268), ('gal', 272), ('iw', 266)):
        value = profile[key]
        if value is not None:
            word(value)
        if not multi:
            instances[entity] = () if value is None else (value,)
    issues = []
    # Multiple connections resolve their effective pointers on each
    # Create. Downstream broadcast deliberately leaves the GAL unused.
    if not multi and profile['iw'] is not None and (profile['ctp'] is None or profile['gal'] is None):
        issues.append('Ethernet interworking requires GEM CTP and GAL')
    pm = performance_classes(profile)
    for i, row in enumerate(profile['requests'], 1):
        if (type(row) is not dict or not REQUEST <= set(row)
                or row['format'] not in ('basic', 'extended') or row['operation'] not in OPERATIONS
                or type(row['mask']) is not str or not re.fullmatch('[0-9a-fA-F]{4}', row['mask'])):
            raise ValueError('Invalid OMCI request')
        entity, instance = word(row['class']), word(row['instance'])
        op, mask = row['operation'], int(row['mask'], 16)
        check_request_fields(row, multi, profile['iw'])
        empty_olt = router and entity == 131 and op == 'set' and not mask
        if not empty_olt and bool(mask) != (op in ('get', 'set', 'get_next', 'get_current_data', 'set_table')):
            raise ValueError('Mask does not match the operation')
        prefix = f'Request {i} · class {entity} · '
        ext = row['format'] == 'extended'
        if ext and profile['inventory'] != 'extended':
            issues.append(prefix + 'Extended format unavailable')
        if entity == 287:
            readable, writable, widths, create = (0xc000 if inventory else 0), 0, (4, 4), False
        elif entity in PM:
            readable, writable, widths = PM[entity]
            create = True
            if entity not in pm:
                issues.append(prefix + 'Performance source unavailable')
        elif entity in classes:
            readable, create, writable, widths = classes[entity]
            # Accept multicast compatibility tables on Set only. The related
            # port of a queue is fixed even when written with the same value.
            writable |= {281: 0x00c0, 309: 0x0380, 310: 0x0600}.get(entity, 0)
            if entity == 277:
                writable &= ~0x0400
        elif entity in CLASSES:
            readable = readable_mask(entity, inventory, caps)
            _, writable, widths = CLASSES[entity]
            if entity == 263:
                widths += (1, 1, 2, 1, 1, 0, 2, 1, 1)
                writable |= readable & (ANI_ARC | 0x0033)
            create = entity in PATH
            if not inventory and entity in (256, 257):
                writable = 0
        else:
            issues.append(prefix + 'Class not implemented')
            continue
        if not readable:
            issues.append(prefix + 'Board inventory required')
            continue
        if entity in instances and instance not in instances[entity]:
            issues.append(prefix + 'Instance outside the profile')
        if op in IMAGE:
            required = 'software_download' if op in IMAGE[:3] else op
            if entity != 7 or required not in caps:
                issues.append(prefix + 'Software operation unavailable')
        elif op == 'reboot':
            if entity != 256 or 'reboot' not in caps:
                issues.append(prefix + 'Reboot unavailable')
        elif op == 'test':
            if entity == 263:
                if 'ani_test' not in caps and not any(key in caps for key in ANI_POWER):
                    issues.append(prefix + 'Optical line supervision unavailable')
            elif entity not in (6, 256) or not inventory:
                issues.append(prefix + 'Self-test unavailable')
        elif op in ('create', 'delete'):
            if not create:
                issues.append(prefix + 'Operation unavailable for the class')
            elif entity in classes and instance == 65535 and not (multi and entity == 47):
                issues.append(prefix + 'Reserved instance')
        elif op in MIB + ALARMS:
            if entity != 2:
                issues.append(prefix + ('MIB' if op in MIB else 'Alarm') + ' operations require class 2')
            elif row.get('ani_arc') and not ANI_POWER.keys() & set(caps):
                issues.append(prefix + 'ANI-G reporting control unavailable')
        elif op == 'synchronize_time':
            if entity != 256:
                issues.append(prefix + 'Synchronize Time requires ONU-G')
        elif op == 'set_table':
            if not ext or entity != 171 or mask != 0x0400:
                issues.append(prefix + 'Set Table requires the extended VLAN operation table')
        elif op == 'get_current_data' and entity not in SOURCES:
            issues.append(prefix + 'Get Current Data requires a performance monitoring entity')
        elif op == 'get_next':
            if entity == 287:
                if mask not in (0x8000, 0x4000):
                    issues.append(prefix + 'Get Next requires a single OMCI capability table')
            elif entity != 171 or mask != 0x0400:
                issues.append(prefix + 'Get Next requires the VLAN operation table')
        else:
            reading = op in ('get', 'get_current_data')
            unsupported = mask & ~(readable if reading else writable)
            if unsupported:
                issues.append(prefix + f'Attributes do not match {op} · {unsupported:04x}')
            if not ext:
                size = sum(n for j, n in enumerate(widths) if mask & (0x8000 >> j))
                if op == 'get' and entity == 171 and mask & 0x0400:
                    size -= 12  # The Get returns a four-byte table length.
                if reading and size > 25:
                    issues.append(prefix + 'Basic Get response exceeds 25 bytes of attributes')
                if op == 'set' and size > 30:
                    issues.append(prefix + 'Basic Set exceeds 30 bytes of attributes')
    return {'inventory': profile['inventory'], 'requests': len(profile['requests'])}, issues


def upload_rows(profile, active, pointers, fmt):
    """Freeze fixed records, subscriber inventory and connection slots in wire order."""
    ext = fmt == 'extended'
    full = profile['inventory'] != 'missing'
    fixed = inventory_ids(profile)
    multi = bool(profile.get('subscriber', {}).get('tconts'))
    router = 6 in fixed
    rows = [(2, 0, 0x8000), (256, 0, 0xf600 if ext and full else 0xa000),
            (257, 0, 0xdf00 if ext and full else 0xc000), (262, profile['tcont'], 0xe000)]
    if not multi and (268, profile['ctp']) in active:
        rows.append((268, profile['ctp'], 0xfa80))
    if full:
        if not router:
            rows.append((5, 256, 0xc000))
        ani = readable_mask(263, full, profile.get('capabilities', ()))
        rows.extend(((7, 0, 0xf000), (7, 1, 0xf000), (263, fixed[263][0], ani)))
        if not ext:
            rows.extend(((256, 0, 0x5600), (257, 0, 0x1f00)))
    if not multi:
        for entity, name, bits in ((272, 'gal', 0x8000), (266, 'iw', 0xf300)):
            if (entity, profile[name]) in active:
                rows.append((entity, profile[name], bits))

    def append_me(entity, instance):
        bits = (ROUTER if entity in ROUTER else BRIDGE)[entity][0]
        if entity == 171:
            bits &= ~0x0400
        rest = 0 if ext else {131: 0x2000, 130: 0x0020, 6: 0x0738, 309: 0x007f}.get(entity, 0)
        rows.append((entity, instance, bits & ~rest))
        if rest:
            rows.append((entity, instance, rest))

    if 'subscriber' in profile:
        for entity in (131, 264, 11, 329) + ((5, 6) if router else ()):
            for instance in fixed[entity]:
                append_me(entity, instance)
        ordered = sorted(active, key=active.get)
        dynamic = [key for key in ordered if key[0] not in PATH and key[0] not in PM]
        if not multi:
            for key in dynamic:
                append_me(*key)
        for instance in fixed[277]:
            append_me(277, instance)
        if multi:
            rows.extend((262, i, 0xe000) for i in fixed[262][1:])
            rows.extend((272, i, 0x8000) for cls, i in ordered if cls == 272)
            attached = {ctp: i for (cls, i), (ctp, _) in pointers.items() if cls == 266}
            for cls, i in ordered:
                if cls == 268:
                    rows.append((268, i, 0xfa80))
                    if i in attached:
                        rows.append((266, attached[i], 0xf300))
            for key in dynamic:
                append_me(*key)
    for entity, instance in sorted(active, key=active.get):
        if entity in PM:
            if entity in SOURCES:
                rows.append((entity, instance, 0x4000))
            else:
                rows.append((entity, instance, 0xfe00 if ext else 0xfc00))
                if not ext:
                    rows.append((entity, instance, 0x0200))
    return [{'class': entity, 'instance': instance, 'mask': f'{mask:04x}'}
            for entity, instance, mask in rows]


def free_slot(active, entity, multi):
    """Reuse the first free slot in the appropriate pool, including after Delete."""
    if entity in PM:
        used = {slot for (cls, _), slot in active.items() if cls in PM}
        slots = range(16)
    elif entity in PATH:
        used = {slot for (cls, _), slot in active.items() if cls == entity}
        slots = range((4 if entity == 272 else 12) if multi else 1)
    else:
        used = {slot for (cls, _), slot in active.items() if cls not in PATH and cls not in PM}
        if multi and entity == 171 and sum(cls == 171 for cls, _ in active) >= 2:
            return None
        slots = range(48) if multi else [i for i, cls in enumerate(SLOTS) if cls == entity]
    return next((i for i in slots if i not in used), None)


def check_iw(key, ctp, gal, active, pointers, downstream):
    if (268, ctp) not in active or (gal is not None and (272, gal) not in active):
        return 'Create the GEM CTP and the GAL before the Ethernet interworking'
    if (ctp in downstream) != (gal is None):
        return 'Interworking and GEM CTP directions differ'
    if any(other != key and other[0] == 266 and target == ctp
           for other, (target, _) in pointers.items()):
        return 'GEM CTP already has an Ethernet interworking instance'
    return None


def apply_dynamic(profile, row, active, pointers, downstream):
    entity, instance, op = row['class'], row['instance'], row['operation']
    key = (entity, instance)
    sub = profile.get('subscriber', {})
    if op == 'create':
        if key in active:
            return 'Instance already created'
        if entity == 312 and instance not in inventory_ids(profile)[263]:
            return 'FEC counters require the associated ANI-G'
        if entity in (321, 322, 341) and (268 if entity == 341 else 47, instance) not in active:
            return 'Create the associated port before its performance monitor'
        slot = free_slot(active, entity, sub.get('tconts'))
        if slot is None:
            return 'No free slot for this instance'
        if entity in (266, 281):
            ctp, gal = row.get('ctp', profile['ctp']), row.get('gal', profile['gal'])
            if entity == 266:
                reason = check_iw(key, ctp, gal, active, pointers, downstream)
                if reason:
                    return reason
            pointers[key] = (ctp, gal)
        if entity == 268 and row.get('direction') == 'downstream':
            downstream.add(instance)
        active[key] = slot
    elif key not in active:
        return 'Instance not created yet or already deleted'
    elif op == 'delete':
        if ((entity == 268 and (341, instance) in active) or
                (entity == 47 and any((cls, instance) in active for cls in (321, 322)))):
            return 'Delete the associated performance monitor before its port'
        for (cls, _), (ctp, gal) in pointers.items():
            if key == (268, ctp) or (key == (272, gal) and (cls == 266 or gal != 0)):
                if cls == 281:
                    return 'Delete or redirect the multicast interworking before the entity it refers to'
                return 'Delete the Ethernet interworking before the entity it refers to'
        active.pop(key)
        pointers.pop(key, None)
        if entity == 268:
            downstream.discard(instance)
    elif op == 'set' and entity == 268 and 'direction' in row:
        passive = row['direction'] == 'downstream'
        if passive != (instance in downstream):
            if not sub.get('router', True):
                return 'Changing the direction requires the router profile'
            if any(ctp == instance and (cls == 266 or not passive)
                   for (cls, _), (ctp, _) in pointers.items()):
                return 'Release the interworking before changing the GEM direction'
            if passive:
                downstream.add(instance)
            elif int(row['mask'], 16) & 0x4000:
                downstream.remove(instance)
            else:
                return 'A new upstream requires the T-CONT in the same Set'
    elif op == 'set' and key in pointers:
        ctp, gal = pointers[key]
        target, new_gal = row.get('ctp', ctp), row.get('gal', gal)
        if entity == 266:
            if gal is None:
                if new_gal not in (None, 0, 65535):
                    return 'Broadcast interworking has no GAL association'
                new_gal = None
            if not sub.get('router', True) and (target, new_gal) != (ctp, gal):
                return 'Moving Ethernet interworking requires the router profile'
            reason = check_iw(key, target, new_gal, active, pointers, downstream)
            if reason:
                return reason
        pointers[key] = target, new_gal
    return None


class AlarmReadings:
    """Freeze eligible instances in the order used by uf_pm_alarms."""

    def __init__(self, profile):
        optical = ANI_POWER.keys() & set(profile.get('capabilities', ()))
        self.ani = inventory_ids(profile)[263][0] if optical else None
        self.current = None
        self.readings = []

    def start(self, entry, active, now):
        # Only an observation at the audit establishes ARC. A Set mask
        # alone gives neither the value nor the time of automatic release.
        filtered = entry.get('alarm_mode', 0) and entry.get('ani_arc', 0)
        targets = [(263, self.ani)] if self.ani is not None and not filtered else []
        eligible = (321, 322) if filtered else (312, 321, 322)
        targets.extend(key for key in sorted(active, key=active.get) if key[0] in eligible)
        limit = len(targets)
        count = entry.get('alarm_count', None if limit else 0)
        if count is not None and count > limit:
            return f'Alarm count exceeds the {limit} possible reporting instances'
        self.current = dict(request=entry['request'], format=entry['format'], mode=entry.get('alarm_mode', 0),
                            count=count, max_count=limit, next_requests=0)
        if 'ani_arc' in entry:
            self.current['ani_arc'] = entry['ani_arc']
        self.targets = targets
        self.positions = {}
        self.readings.append(self.current)
        self.last = now
        self.index = 0

    def observe(self, entry, index):
        """The returned list is an ordered subset of the frozen instances."""
        target = entry['alarm_class'], entry['alarm_instance']
        if target not in self.targets:
            return 'Alarm instance outside the frozen audit'
        position = self.targets.index(target)
        if self.positions.get(index, position) != position:
            return 'Alarm instance changed at the same snapshot index'
        # Every skipped candidate reduces the maximum possible number
        # of records. The number skipped cannot decrease at a later index.
        skipped = position - index
        if skipped < 0 or any((i < index and pos - i > skipped) or (i > index and pos - i < skipped)
                              for i, pos in self.positions.items()):
            return 'Alarm index conflicts with the frozen instance order'
        audit = self.current
        limit = len(self.targets) - skipped
        if audit['count'] is not None and limit < audit['count']:
            return 'Alarm instance conflicts with the snapshot count'
        self.positions[index] = position
        if audit['count'] is None:
            audit['max_count'] = min(audit['max_count'], limit)
        audit['records'] = [{'index': i, 'class': self.targets[pos][0], 'instance': self.targets[pos][1]}
                            for i, pos in sorted(self.positions.items())]

    def read(self, entry, now):
        audit = self.current
        index = entry.get('sequence', self.index if audit else 0)
        reply = entry['alarm_next'] = dict(index=index, reply='empty')
        if not audit:
            return 'Get All Alarms was not started'
        reply['snapshot'] = audit['request']
        audit['next_requests'] += 1
        if now - self.last >= SNAPSHOT_MS:
            return 'Alarm snapshot expired'
        if audit['format'] != entry['format']:
            return 'Format differs from the start of the alarm audit'
        count = audit['count']
        if index >= (audit['max_count'] if count is None else count):
            # Both a zero-filled baseline body and a null extended body
            # denote an empty reply. Neither renews the snapshot.
            if 'alarm_class' in entry:
                return 'Alarm record supplied for an empty reply'
            return
        if 'alarm_class' in entry:
            reason = self.observe(entry, index)
            if reason:
                return reason
        reply['reply'] = 'record' if count is not None or index <= max(self.positions, default=-1) else 'possible'
        self.last = now
        self.index = index + 1


def pm_clock(sync, now):
    """G.988 I.4. The interval number is one byte and the phase is ONU-wide."""
    request, start = sync
    number, phase = divmod(now - start, PM_PERIOD_MS)
    return dict(sync_request=request, interval=number % 256, remaining_ms=PM_PERIOD_MS - phase)


class TableRead:
    """One frozen table. A failed continuation changes neither position nor expiry."""

    def __init__(self, instance, now, low, high):
        self.instance = instance
        self.last = now
        self.index = 0
        self.low, self.high = low, high

    def read(self, entry, now):
        name = 'VLAN operation table' if entry['class'] == 171 else 'OMCI capability table'
        if now - self.last >= SNAPSHOT_MS:
            return name + ' expired'
        index = entry.get('sequence', self.index)
        # A.1.2 treats a table as bytes, even mid-row. Each supported
        # table fits in a single extended response.
        chunk = 29 if entry['format'] == 'basic' else 1966
        offset = index * chunk
        if offset >= self.high:
            return 'Get Next sequence outside the ' + name
        length = min(chunk, self.high - offset)
        if offset + length > self.low:
            length = None  # Unknown treatment data can change the row count.
        entry['fragment'] = dict(index=index, offset=offset, size=length)
        self.index, self.last = index + 1, now
        return None


def vlan_table_request(entry, now, rows, cursors):
    """Track the live row count separately from a Get copy, including across Delete."""
    instance, op = entry['instance'], entry['operation']
    if op == 'create':
        rows[instance] = (3, 3)  # Untagged, single-tag and double-tag defaults.
    elif op == 'delete':
        del rows[instance]
    elif int(entry['mask'], 16) & 0x0400:
        low, high = rows[instance]
        if op == 'set':
            # Without the row key and treatment, a Set can delete, replace or insert.
            rows[instance] = max(0, low - 1), min(VLAN_ROWS, high + 1)
        elif op == 'set_table':
            rows[instance] = (0, VLAN_ROWS)
        elif op == 'get':
            if 'table_rows' in entry:
                count = entry['table_rows']
                if not low <= count <= high:
                    return 'VLAN operation table length inconsistent with earlier requests'
                rows[instance] = low, high = count, count
            cursors[0x0400] = TableRead(instance, now, low * VLAN_ROW_BYTES, high * VLAN_ROW_BYTES)
            entry['table_sizes'] = {'0400': low * VLAN_ROW_BYTES if low == high else None}
    return None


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
    catalog = omci_catalog(profile) if profile['inventory'] != 'missing' else None
    first_extended = None
    active, pointers = {}, {}
    downstream = set()
    download = None
    # Start invalidates its target until End succeeds, even across MIB Reset.
    invalid_images = set()
    alarms = AlarmReadings(profile)
    sync = None
    now = 0
    cursors = {}
    vlan_rows = {}
    upload = None
    frozen = []
    for number, row in enumerate(profile['requests'], 1):
        now += row.get('elapsed_ms', 0)
        entity, op, fmt = row['class'], row['operation'], row['format']
        entry = dict(row, request=number)
        reason = None
        if op == 'mib_reset':
            download = None
            alarms.current = None
            cursors.clear()
            active.clear()
            pointers.clear()
            downstream.clear()
            vlan_rows.clear()
            upload, frozen = None, []
        elif op == 'synchronize_time':
            sync = number, now - row.get('pm_offset_s', 0) * 1000
            entry['pm_clock'] = pm_clock(sync, now)
        elif op == 'get_all_alarms':
            reason = alarms.start(entry, active, now)
        elif op == 'get_all_alarms_next':
            reason = alarms.read(entry, now)
        elif op == 'mib_upload':
            frozen = upload_rows(profile, active, pointers, fmt)
            upload_time = now
            upload = dict(request=number, format=fmt, lines=len(frozen), read_count=0)
            result['mib_readings'].append(upload)
            entry['lines'] = len(frozen)
        elif op == 'mib_upload_next':
            if upload is None:
                reason = 'The MIB upload was not started'
            elif now - upload_time >= SNAPSHOT_MS:
                reason = 'MIB upload expired'
            elif upload['format'] != fmt:
                reason = 'Format differs from the start of the MIB upload'
            elif upload['read_count'] == len(frozen):
                reason = 'No further line in this MIB upload'
            else:
                entry['line'] = dict(frozen[upload['read_count']], index=upload['read_count'])
                upload['read_count'] += 1
                upload_time = now
        elif op == 'get_next':
            cursor = cursors.get(int(row['mask'], 16))
            if cursor is None or cursor.instance != row['instance']:
                name = 'VLAN operation table' if entity == 171 else 'OMCI capability table'
                reason = 'Get the matching ' + name + ' first'
            else:
                reason = cursor.read(entry, now)
        elif entity == 287:
            mask = int(row['mask'], 16)
            result['catalog'] = catalog
            table_sizes = {}
            for bit, key, width in ((0x8000, 'classes', 2), (0x4000, 'messages', 1)):
                if mask & bit:
                    size = width * len(catalog[key])
                    table_sizes[f'{bit:04x}'] = size
                    cursors[bit] = TableRead(row['instance'], now, size, size)
            entry['table_sizes'] = table_sizes
        elif op == 'start_software_download':
            if download is not None:
                reason = 'A software download is already in progress'
            else:
                download = (row['instance'], False)
                invalid_images.add(row['instance'])
        elif op in ('download_section', 'end_software_download'):
            if not download or download[0] != row['instance']:
                reason = 'No matching software download'
            elif op == 'download_section':
                download = (download[0], True)
            elif not download[1]:
                reason = 'No image section received'
            else:
                invalid_images.discard(row['instance'])
                download = None
        elif op in ('activate_software', 'commit_software', 'reboot') and download:
            reason = 'A software download is still in progress'
        elif op in ('activate_software', 'commit_software') and row['instance'] in invalid_images:
            reason = 'The software download for this image did not finish'
        elif entity in PM or entity in PATH or entity in SLOTS or entity in ROUTER and ROUTER[entity][1]:
            reason = apply_dynamic(profile, row, active, pointers, downstream)
            if not reason and entity in SOURCES and op in ('get', 'get_current_data'):
                mask = int(row['mask'], 16)
                if mask & 0x8000 and sync:
                    entry['pm_clock'] = pm_clock(sync, now)
                if mask & 0x3fff:
                    entry['pm_bin'] = 'current' if op == 'get_current_data' else 'previous'
            if not reason and entity == 171:
                reason = vlan_table_request(entry, now, vlan_rows, cursors)
        if reason:
            issues.append(f'Request {number} · class {entity} · {reason}')
        elif fmt == 'extended' and first_extended is None:
            first_extended = number
        entry.update(consistent=not reason, dynamic_classes=sorted({cls for cls, _ in active}))
        result['sequence'].append(entry)
    if alarms.readings:
        result['alarm_readings'] = alarms.readings
    if not issues and sync:
        result['pm_clock'] = pm_clock(sync, now)
    # One activation per plan. A MIB Reset changes the inventory, not the
    # negotiated notification format. An inconsistent trace is inconclusive.
    if not issues and catalog and 16 in catalog['messages']:
        result['notifications'] = dict(format='extended' if first_extended else 'basic',
                                       first_extended_request=first_extended)
    if 'subscriber' in profile:
        result['instances'] = [{'class': cls, 'instance': i,
                                **(dict(zip(('ctp', 'gal'), pointers[cls, i])) if (cls, i) in pointers else {})}
                               for cls, i in sorted(active)]
    return result, issues
