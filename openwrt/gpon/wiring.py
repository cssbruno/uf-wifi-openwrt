"""Audit a saved UF-WIFI wiring survey against the passive RAM image.

The board and transceiver records are not a pin configuration. No backend
is selected, and no connection, polarity or measurement is inferred.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import sys

HERE = Path(__file__).resolve().parent
if str(HERE.parent) not in sys.path:
    sys.path.insert(0, str(HERE.parent))
import offline
import verify

SOURCES = ('documented', 'measured')
BUS = ('scl', 'sda')
FEEDBACK = ('tx_inhibited', 'powered')
# Software references only, also checked by check_init.py on the archive.
SCRIPT = {'txdis': 2, 'txpwr': 4, 'interrupt': 8}
# Found after the v1 map was recorded with its image. The factory kernel
# drives it high to enable the RTL8290. A complete v1 map still omits it.
UNMAPPED = {'rtl8290_enable': 30}
SIGNALS = (*BUS, *SCRIPT, *FEEDBACK)
IDENTITY = ('board_revision', 'marking', 'part_revision')
CHANNEL = ('port', 'address', 'reference_hz', 'bus_hz', 'readings_without_effect')
PINCTRL = 'e62243d614075904b8b012b2542a00c3b0700173a6c0fd88152e5e7ab5f7c8f1'
GROUPS = {'i2c0': (0, 1), 'i2c1': (8, 9), 'dis_tx': (2,), 'tx_sd': (3,),
          'pled2': (8,), 'pled3': (9,)}
UINT_MAX = 2**32 - 1


def signal_keys(role):
    return ('pin', 'source', 'target', 'reset_level', 'exclusive',
            *(('active',) if role not in BUS else ()),
            *(('independent',) if role in FEEDBACK else ()))


def empty(crc):
    def blank(keys):
        return dict.fromkeys(keys)
    return dict(format='map-v1', crc32=crc, **{
        name: dict(reference=None, **blank(IDENTITY), i2c=blank(CHANNEL),
                   signals={k: blank(signal_keys(k)) for k in SIGNALS}) for name in SOURCES
    })


def software(tree, pinctrl=None):
    verify.verify_tree(tree)
    dt = verify.read_tree(tree)
    ranges = dt[verify.GPIO]['gpio-reserved-ranges']
    pins = sorted(pin for start, count in struct.iter_unpack('>II', ranges)
                  for pin in range(start, start+count))
    if pinctrl is not None:
        # A group name, including dis_tx, is not proof of a usable mux.
        if hashlib.sha256(pinctrl).hexdigest() != PINCTRL:
            raise ValueError('pinctrl version differs from the reference')
        for group, expected in GROUPS.items():
            matches = re.findall(rb'\b'+group.encode()+rb'_pins\[\] = \{ ([0-9, ]+) \};', pinctrl)
            if (len(matches) != 1 or tuple(map(int, matches[0].split(b','))) != expected or
                    pinctrl.count(b'GROUP_AND_FUNCTION(' + group.encode() + b',') != 1):
                raise ValueError('pinctrl group differs')
    return dict(dtb_reservations=pins, groups={k: list(v) for k, v in GROUPS.items()},
                script_parameters=SCRIPT.copy(), outside_map=UNMAPPED.copy(), pinctrl_checked=pinctrl is not None,
                active_i2c_masters=0, mode='passive')


def fields(obj, keys):
    if type(obj) is not dict or set(obj) != set(keys):
        raise ValueError('Fields do not match the map model')


def validate(key, value):
    if value is None:
        return
    limits = {'pin': (0, 95), 'port': (0, 1), 'address': (0, 127),
              'reference_hz': (1, UINT_MAX), 'bus_hz': (1, UINT_MAX)}
    if key in limits:
        lower, upper = limits[key]
        valid = type(value) is int and lower <= value <= upper
    elif key in ('exclusive', 'independent', 'readings_without_effect'):
        valid = type(value) is bool
    elif key in ('reset_level', 'active'):
        valid = value in ('high', 'low') or key == 'reset_level' and value == 'high_impedance'
    else:
        valid = type(value) is str and re.fullmatch('[a-zA-Z0-9][a-zA-Z0-9._-]{0,47}', value)
    if not valid:
        raise ValueError('Invalid value in field ' + key)


def inspect_layer(layer, name, reserved):
    fields(layer, ('reference', *IDENTITY, 'i2c', 'signals'))
    fields(layer['signals'], SIGNALS)
    fields(layer['i2c'], CHANNEL)
    missing, conflicts = {}, []

    def inspect(group, row, keys):
        for k in keys:
            validate(k, row[k])
            if row[k] is None:
                missing.setdefault(group, []).append(k)
            elif row[k] is False:
                conflicts.append(f'{group} · not confirmed: {k}')

    inspect(name, layer, ('reference', *IDENTITY))
    channel = layer['i2c']
    inspect('i2c', channel, CHANNEL)
    if channel['port'] not in (None, 0) or channel['address'] not in (None, 0x55):
        conflicts.append('i2c · route or address does not match the optional reader')
    reference, bus = channel['reference_hz'], channel['bus_hz']
    if reference and bus and (reference % bus or not 1 <= reference // bus <= 1024):
        conflicts.append('i2c · divider not exact or outside the ten-bit field')

    owners = {}
    for role, row in layer['signals'].items():
        keys = signal_keys(role)
        fields(row, keys)
        inspect(role, row, keys)
        if row['source'] is not None and row['source'] == row['target']:
            conflicts.append(role + ' · same source and target')
        pin = row['pin']
        if pin is None:
            continue
        if pin in owners:
            conflicts.append(f'{role} · pin already used by {owners[pin]}')
        owners[pin] = role
        if pin == 40:
            conflicts.append(role + ' · conflicts with the radio reset')
        if pin not in reserved:
            conflicts.append(role + ' · outside the optical reservations of the current DTB')
        if role in SCRIPT and pin != SCRIPT[role]:
            conflicts.append(role + ' · differs from the parameter in the archived script')
        if (role in BUS) != (pin in GROUPS['i2c0']):
            conflicts.append(role + ' · does not match the i2c0 group')
    # Two claimed independent observations cannot share a signal source.
    a, b = (layer['signals'][key]['source'] for key in FEEDBACK)
    if a is not None and a == b:
        conflicts.append('Feedback signals share the same electrical source')
    for role in FEEDBACK:
        source = layer['signals'][role]['source']
        for command in ('txdis', 'txpwr'):
            output = layer['signals'][command]
            if source is not None and source in (output['source'], output['target']):
                conflicts.append(role + ' · feedback at the same point as the command ' + command)
    return dict(absences=missing, conflicts=conflicts)


def check(data, crc, tree, *, pinctrl=None):
    fields(data, ('format', 'crc32', *SOURCES))
    if data['format'] != 'map-v1' or data['crc32'] != crc:
        raise ValueError('Map from another version')
    sw = software(tree, pinctrl)
    reports = {k: inspect_layer(data[k], k, sw['dtb_reservations']) for k in SOURCES}
    mismatch = []

    def compare(a, b, prefix=''):
        for key, x in a.items():
            y = b[key]
            if type(x) is dict:
                compare(x, y, prefix+key+'.')
            elif key != 'reference' and x is not None and y is not None and x != y:
                mismatch.append(prefix+key)

    document, reading = (data[k] for k in SOURCES)
    compare(document, reading)
    if document['reference'] is not None and document['reference'] == reading['reference']:
        mismatch.append('reference')
    outstanding = bool(mismatch) or any(r['conflicts'] or r['absences'] for r in reports.values())
    return dict(crc32=crc, software=sw, physical_trial=False, **reports,
                differences=mismatch, pending=outstanding)


def main():
    parser = argparse.ArgumentParser(description='Compare local records of the transceiver wiring.')
    parser.add_argument('map', type=Path)
    parser.add_argument('--pinctrl', type=Path, help='Local source of the driver from the build')
    args = parser.parse_args()
    try:
        survey = json.loads(offline.read_local(args.map), object_pairs_hook=offline.unique)
        raw = offline.read_local(args.pinctrl) if args.pinctrl else None
        result = check(survey, offline.report()['crc32'], offline.read_local(HERE.parent/'UF-WIFI.dtb'),
                       pinctrl=raw)
    except (OSError, ValueError, KeyError, RuntimeError, RecursionError) as exc:
        parser.error(str(exc) if type(exc) is ValueError else 'Could not compare the local files')
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return int(result['pending'])


if __name__ == '__main__':
    raise SystemExit(main())
