"""Check the sanitized records of the bench, among them the copper tests.

These comparisons have no console, network or device dependencies.
"""
import re
from verify import LAN_SPEEDS


def fields(obj, keys):
    if type(obj) is not dict or set(obj) != set(keys):
        raise ValueError('Invalid fields in the bench record')


def valid(value, condition):
    if value is not None and not condition:
        raise ValueError('Invalid value in the bench record')


def header(record, names, versions=('v1',)):
    fields(record, ('source', 'format', *names))
    if record['source'] not in ('simulation', 'bench') or record['format'] not in versions:
        raise ValueError('Invalid source or format')


def hex_code(value, size):
    valid(value, type(value) is str and re.fullmatch(f'[0-9a-f]{{{size}}}', value))


def check_lan(record, crc):
    """One cable at a time. Compare payload measurements, never raw link counters."""
    header(record, ('crc32', 'limits', 'payload_bytes', 'ports'))
    hex_code(record['crc32'], 8)
    issues = []
    if record['crc32'] != crc:
        issues.append('LAN matrix from another image or without a CRC')

    def number(value, low=0, high=(1 << 64) - 1):
        if type(value) is not int or not low <= value <= high:
            raise ValueError('Invalid number in the LAN matrix')
        return value

    size = number(record['payload_bytes'], 1)
    limits = record['limits']
    fields(limits, ('min_mbps', 'loss_max_ppm', 'return_max_ms'))
    for key, low, high in (('min_mbps', 1, max(LAN_SPEEDS)), ('loss_max_ppm', 0, 1000000),
                           ('return_max_ms', 1, (1 << 63) - 1)):
        if limits[key] is None:
            issues.append('LAN goal not confirmed · ' + key)
        else:
            number(limits[key], low, high)
    if type(record['ports']) is not list or len(record['ports']) != 4:
        raise ValueError('Give all four connectors')
    ports, sockets = set(), set()
    rows = []
    for source in record['ports']:
        fields(source, ('connector', 'port', 'phy', 'outage_confirmed', 'return_ms',
                        'frames_outside_port', 'before', 'after'))
        socket = number(source['connector'], 1, 4)
        port = source['port']
        if type(port) is not str or not re.fullmatch('lan[1-4]', port):
            raise ValueError('Invalid LAN port')
        prefix = f'Connector {socket} · {port} · '
        if port in ports or socket in sockets:
            issues.append(prefix + 'Repeated connector or port')
        ports.add(port)
        sockets.add(socket)
        phy = number(source['phy'], 0, 31)
        # verify.check_tree checks the four labels and PHY handles in the pinned DTB.
        if phy != int(port[-1]) - 1:
            issues.append(prefix + 'PHY differs from the one in the board tree')
        valid(source['outage_confirmed'], type(source['outage_confirmed']) is bool)
        if source['outage_confirmed'] is not True:
            issues.append(prefix + 'Link outage not confirmed')
        if number(source['frames_outside_port']):
            issues.append(prefix + 'Test frame delivered to the wrong port')
        elapsed = number(source['return_ms'], 1)
        if limits['return_max_ms'] is not None and elapsed > limits['return_max_ms']:
            issues.append(prefix + 'Recovery above the limit')
        row = dict(connector=socket, port=port, phy=phy, return_ms=elapsed)
        baseline = None
        for when in ('before', 'after'):
            sample = source[when]
            fields(sample, ('speed_mbps', 'duplex', 'gmac', 'errors', 'discards',
                            'pc_to_onu', 'onu_to_pc'))
            label = prefix + when + ' · '
            speed = number(sample['speed_mbps'], 1)
            duplex = sample['duplex']
            if duplex not in ('full', 'half') or sample['gmac'] not in ('matched', 'unavailable', 'mismatch', None):
                raise ValueError('Invalid LAN state')
            if speed not in LAN_SPEEDS:
                issues.append(label + 'Speed not supported by the board')
            if baseline is None:
                baseline = (speed, duplex)
            elif baseline != (speed, duplex):
                issues.append(label + 'Negotiation changed after the outage')
            if sample['gmac'] != 'matched':
                issues.append(label + 'GMAC rings not confirmed')
            if number(sample['errors']) + number(sample['discards']):
                issues.append(label + 'Error or discard at the endpoints')
            measured = row[when] = dict(speed_mbps=speed, duplex=duplex)
            for direction in ('pc_to_onu', 'onu_to_pc'):
                trace = sample[direction]
                fields(trace, ('sent', 'received', 'duration_us'))
                tx = number(trace['sent'], 1)
                rx = number(trace['received'], 0, tx)
                us = number(trace['duration_us'], 1)
                path = label + direction + ' · '
                # Bits per microsecond equal Mbit/s. Compare unrounded products.
                if tx * size * 8 > speed * us:
                    issues.append(path + 'Load above the negotiated capacity')
                if not rx or (limits['min_mbps'] is not None and rx * size * 8 < limits['min_mbps'] * us):
                    issues.append(path + 'Not enough throughput')
                if limits['loss_max_ppm'] is not None and (tx - rx) * 1000000 > tx * limits['loss_max_ppm']:
                    issues.append(path + 'Loss above the goal')
                measured[direction] = dict(mbps=round(rx * size * 8 / us, 6), lost=tx-rx,
                                           loss_ppm=round((tx-rx) * 1000000 / tx, 6))
        rows.append(row)
    return dict(source=record['source'], ports=sorted(rows, key=lambda r: r['connector'])), issues
