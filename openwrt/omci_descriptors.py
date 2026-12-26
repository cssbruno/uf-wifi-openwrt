"""Compare sanitized GMAC descriptor words with the UF-WIFI RAM driver.

All words are CPU-native. The address, SDU and optical identity are excluded.
No signal from this module is used to configure a controller.
"""
from bench_records import fields, header, hex_code

# TX control word by record format. Format v1 belongs to image 21d1b9a1 and
# older ones, which set bit 27 for management. Stock clears it, and so does
# every image that writes format v2. A record keeps the rules of its image.
TX_CONTROL = {'v1': 0x38800000, 'v2': 0x30800000}


def integer(value, high, low=0):
    if type(value) is not int or not low <= value <= high:
        raise ValueError('Invalid numeric value in the GMAC record')


def flag(value, expected, label, issues):
    if value is not None and type(value) is not bool:
        raise ValueError('Invalid descriptor state')
    if value is not expected:
        issues.append(label)


def words(raw, count):
    if type(raw) is not list or len(raw) != count:
        raise ValueError('Wrong number of control words')
    for word in raw:
        hex_code(word, 8)
    if None in raw:
        return None
    return [int(word, 16) for word in raw]


def rx_errors(done, length, sid, end, version):
    """Mirror uf_gmac_rx_done, EOR in uf_omcc_poll and uf_gmac_mgmt_rx_size."""
    control, tag, route = done
    errors = []
    if control & 0x80000000:
        errors.append('OWN is still with the GMAC')
    if control & 0x40000000 != end:
        errors.append('End of the RX ring does not match')
    if control & 0x39200000 != 0x30000000:
        errors.append('Fragmentation or receive error')
    # From v2 on, the GMAC may count four bytes more than the message has.
    if control & 0x3fff not in ((length,) if version == 'v1' else (length, length + 4)):
        errors.append('Received length differs from the OMCI message')
    if (tag & 0xffe10000) != (0x80000000 | (229 << 21)):
        errors.append('Delivery reason or RX tag does not match')
    if (route >> 16) & 15 != 5:
        errors.append('Source is not PON port 5')
    if (route >> 22) & 127 != sid:
        errors.append('Receive SID differs from the OMCC')
    return errors


def tx_expected(length, sid, end, version):
    # uf_gmac_tx_plan_size and uf_gmac_pon_tx_returned for management.
    return [TX_CONTROL[version] | length | end, 0x80200000, 0x00b00000 | sid, 0]


def check_descriptors(record, crc, binding=None, queues=None):
    header(record, ('crc32', 'epoch', 'omcc_gem', 'sid_omcc', 'extended', 'rx', 'tx', 'samples'),
           tuple(TX_CONTROL))
    hex_code(record['crc32'], 8)
    integer(record['epoch'], (1 << 64) - 1, 1)
    integer(record['omcc_gem'], 4095)
    sid = record['sid_omcc']
    integer(sid, 127)
    if type(record['extended']) is not bool or type(record['samples']) is not list:
        raise ValueError('Invalid management format')
    issues = []
    if record['crc32'] != crc:
        issues.append('GMAC · RAM image different or missing')
    if binding:
        session, service = binding
        if session['epoch'] != record['epoch'] or service['omcc_gem'] != record['omcc_gem']:
            issues.append('GMAC · Management session or GEM differs from the binding')
        if service['omci'] == 'extended' and not record['extended']:
            issues.append('GMAC · The binding requires the extended format')
    if queues and (queues['sid_omcc'] != sid or queues['source'] != record['source']):
        issues.append('GMAC · Management SID or source differs from the queues')

    rx, tx = record['rx'], record['tx']
    shape = ('positions', 'step', 'offset')
    fields(rx, (*shape, 'readings'))
    fields(tx, ('positions', 'queue_api', 'poll'))
    for name in shape:
        integer(rx[name], 0xffffffff)
    for name in tx:
        integer(tx[name], 0xffffffff)
    for ring, minimum, label in ((rx, 8, 'RX'), (tx, 16, 'TX')):
        count = ring['positions']
        if not minimum <= count <= 2048 or count & (count - 1):
            issues.append(f'GMAC · Number of positions does not match in {label}')
    capacity = rx['step'] - rx['offset']
    if rx['step'] > 4095 or rx['step'] % 4 or capacity < (1980 if record['extended'] else 48):
        issues.append('GMAC · RX ring step or usable space does not match')
    if tx['queue_api'] != 4 or tx['poll'] != 1:
        issues.append('GMAC · Management queue or TX command does not match')
    if type(rx['readings']) is not list:
        raise ValueError('Invalid RX ring readings')
    if len(rx['readings']) != 2:
        issues.append('GMAC · Two consecutive readings of the same RX setup are required')
    for i, row in enumerate(rx['readings'], 1):
        fields(row, (*shape, 'base_matches'))
        flag(row['base_matches'], True, f'RX · Reading {i} · Base not confirmed', issues)
        for name in shape:
            if row[name] is not None:
                integer(row[name], 0xffffffff)
            if row[name] != rx[name]:
                issues.append(f'RX · Reading {i} · {name} missing or different')

    counts = {d: {'basic': 0, 'extended': 0} for d in ('rx', 'tx')}
    for i, row in enumerate(record['samples'], 1):
        fields(row, ('direction', 'format', 'index', 'omci_bytes', 'dma_matches',
                     'fcs_in_buffer', 'omci_integrity', 'published', 'returned'))
        direction, fmt = row['direction'], row['format']
        if direction not in ('rx', 'tx') or fmt not in ('basic', 'extended'):
            raise ValueError('Invalid direction or format')
        counts[direction][fmt] += 1
        label = f'GMAC · Sample {i} · {direction.upper()} · '
        index, size = row['index'], row['omci_bytes']
        integer(index, 0xffffffff)
        integer(size, 65535)
        total = record[direction]['positions']
        if index >= total:
            issues.append(label + 'Position outside the ring')
        end = 0x40000000 if index == total - 1 else 0
        if (fmt == 'basic' and size != 48 or
                fmt == 'extended' and (not record['extended'] or not 14 <= size <= 1980)):
            issues.append(label + 'OMCI length or format does not match')
        flag(row['dma_matches'], True, label + 'DMA mapping not confirmed', issues)
        flag(row['fcs_in_buffer'], False, label + 'Absence of the Ethernet FCS not confirmed', issues)
        flag(row['omci_integrity'], True, label + 'OMCI integrity not confirmed', issues)
        width = 3 if direction == 'rx' else 4
        posted, returned = (words(row[k], width) for k in ('published', 'returned'))
        if direction == 'rx':
            expected = [0x80000000 | end | rx['step'], 0, 0]
            if size > capacity:
                issues.append(label + 'Message larger than the usable RX space')
            if returned is not None:
                issues.extend(label + error for error in rx_errors(returned, size, sid, end, record['format']))
        else:
            expected = tx_expected(size, sid, end, record['format'])
            if returned is not None and returned != expected:
                issues.append(label + 'TX control, length or route changed on return')
            expected[0] |= 0x80000000
        if returned is None:
            issues.append(label + 'Incomplete return')
        if posted != expected:
            issues.append(label + 'Publication incomplete or not as expected')
    for direction, totals in counts.items():
        for fmt, count in totals.items():
            if not count and (fmt == 'basic' or record['extended']):
                issues.append(f'GMAC · Missing sample of format {fmt} in {direction.upper()}')
    return dict(source=record['source'], samples=len(record['samples']), per_direction=counts,
                rx_readings=len(rx['readings']), binding_included=binding is not None,
                queues_included=queues is not None), issues
