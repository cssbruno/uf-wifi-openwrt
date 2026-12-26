# SPDX-License-Identifier: GPL-2.0-only
"""What the image with the laser adds to the kernel and to the tree of the board."""
import struct

from verify import GPIO, check

SWITCH = (b'uf_fiber\0', b'laser-off\n', b'laser-on vlan=', b'fiber=v1 state=%s',
          b'UF-WIFI fiber line available, laser off until ordered\n')
SWITCH_NODE = '/ethernet-switch@1b000000'
BUS = SWITCH_NODE+'/i2c@b4'


def words(*values):
    return struct.pack(f'>{len(values)}I', *values)


def take_laser(base, tree):
    """Check the pins, the bus and the two resets of the laser, and expect them in the base."""
    bank = base[GPIO]['phandle'] = words(0x100)
    check(tree.pop(BUS+'/i2c@0', None) == {'reg': words(0), '#address-cells': words(1),
                                           '#size-cells': words(0), 'clock-frequency': words(100000)}, 'Laser bus')
    base[BUS]['status'] = b'okay\0'
    base[GPIO]['gpio-reserved-ranges'] = words(0, 2, 3, 1, 8, 2)
    # The last cell is the polarity: zero is active high, one active low.
    base[SWITCH_NODE] |= {'txdis-gpios': bank+words(2, 0), 'txpwr-gpios': bank+words(4, 1),
                          'chip-gpios': bank+words(30, 0)}
    # The reset of the switch, then bits 5 and 25 of 0x1800063c.
    whole, blocks = (base[f'/soc/reset-controller@{at}']['phandle'] for at in ('44', '63c'))
    base[SWITCH_NODE] |= {'resets': whole+words(0)+blocks+words(5)+blocks+words(25),
                          'reset-names': b'switch\0ponpbo\0ponpbo2\0'}
