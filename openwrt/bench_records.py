"""Check sanitized idle readings, copper tests and a recorded return to bank 0.

These comparisons have no console, network or device dependencies.
"""
import re
from verify import LAN_SPEEDS

INSTALLED = '9c457380'
BITS = ('clock_stop', 'override125', 'burst_override')
CONTROLS = ('clock stop selected', '125 MHz override', 'burst override')
IDLE = {'profile': 'matched', 'mode': '0x1f', 'rst_done': 0, 'soft_rst': 0}
PANEL = {'profile': 'Two copies verified in RAM', 'lane': 'Off', 'reset': 'Not confirmed'}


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


def idle_readings(record, crc, kernel):
    header(record, ('crc32', 'kernel_before', 'kernel_after', 'same_boot', 'samples', 'luci'))
    issues = []
    hex_code(record['crc32'], 8)
    if record['crc32'] != crc:
        issues.append('RAM image different or missing')
    for name in ('kernel_before', 'kernel_after'):
        hex_code(record[name], 64)
        if record[name] != kernel:
            issues.append(f'{name} · Kernel identifier not confirmed')
    valid(record['same_boot'], type(record['same_boot']) is bool)
    if record['same_boot'] is not True:
        issues.append('Same boot for all three samples not confirmed')
    samples = record['samples']
    if type(samples) is not list or len(samples) != 3:
        raise ValueError('Three samples are required')
    panel = record['luci']
    if panel is not None:
        fields(panel, (*PANEL, 'controls'))
        for value in panel.values():
            valid(value, type(value) is str and 0 < len(value) <= 128)
    else:
        issues.append('LuCI · The independent panel reading is missing')
    for i, sample in enumerate(samples, 1):
        fields(sample, (*IDLE, *BITS))
        valid(sample['profile'], sample['profile'] in
              ('matched', 'missing', 'invalid', 'mismatch', 'unsupported', 'unavailable'))
        valid(sample['mode'], type(sample['mode']) is str and re.fullmatch('0x[01][0-9a-f]', sample['mode']))
        for key in ('rst_done', 'soft_rst', *BITS):
            v = sample[key]
            valid(v, type(v) is int and v in (0, 1))
        for key, value in sample.items():
            if value is None or value != IDLE.get(key, samples[0][key]):
                issues.append(f'Sample {i} · {key} missing or different')
    controls = ', '.join(label for key, label in zip(BITS, CONTROLS) if samples[0][key])
    if panel is not None:
        expected = dict(PANEL, controls=controls or 'No stop or override selected')
        for key, value in expected.items():
            if panel[key] != value:
                issues.append(f'LuCI · {key} missing or different')
    # Never echo the panel text, fingerprints from the input or arbitrary metadata.
    return {'source': record['source'], 'samples': samples, 'luci_reported': panel is not None}, issues


def check_return(record, crc):
    flags = ('autostart', 'no_new_load', 'profile_preserved')
    header(record, (*flags, 'before', 'ram', 'after'))
    issues = []
    for key in flags:
        valid(record[key], type(record[key]) is bool)
        if record[key] is not True:
            issues.append(f'Return · {key} not confirmed')
    versions = {}
    for phase, expected in (('before', INSTALLED), ('ram', crc), ('after', INSTALLED)):
        state = record[phase]
        fields(state, ('crc32', 'profile_intact', 'mode', 'vlans', 'luci', 'port', 'responses'))
        hex_code(state['crc32'], 8)
        versions[phase] = state['crc32']
        if state['crc32'] != expected:
            issues.append(f'{phase} · Version missing or not the expected one')
        valid(state['mode'], state['mode'] in ('auto', 'bench'))
        valid(state['port'], state['port'] in ('lan1', 'lan2', 'lan3', 'lan4'))
        valid(state['responses'], type(state['responses']) is int and 0 <= state['responses'] <= 3)
        for name in ('profile_intact', 'luci'):
            valid(state[name], type(state[name]) is bool)
            if state[name] is not True:
                issues.append(f'{phase} · {name} not confirmed')
        if state['responses'] != 3:
            issues.append(f'{phase} · Incomplete LAN replies')
        vids = state['vlans']
        valid(vids, type(vids) is list and len(vids) <= 17 and
              all(type(v) is int and 1 <= v <= 4083 for v in vids) and len(set(vids)) == len(vids))
        if not vids or 600 not in vids:
            issues.append(f'{phase} · Local VLAN 600 not confirmed')
        for name in ('mode', 'port'):
            if state[name] is None or state[name] != record['before'][name]:
                issues.append(f'{phase} · {name} missing or different from the reference')
    if set(record['before']['vlans'] or ()) != set(record['after']['vlans'] or ()):
        issues.append('Return · The VLAN list changed')
    return {'source': record['source'], 'versions': versions}, issues


def check_lan(record, crc, reports=None):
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
                if reports is not None:
                    report = reports.get(port)
                    if not report or baseline != (report['speed_mbps'], report['duplex']):
                        issues.append(label + 'Negotiation missing or different from the monitor report')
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
