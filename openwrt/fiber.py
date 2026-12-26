"""Build and check the RAM-only router that can light the fiber.

It is the router image plus the owner of the laser and one switch on the
internet page. The laser stays off at power-on and after every reboot. The
image never goes to flash. Without an option this only checks it on the PC.
"""
import argparse
from pathlib import Path
import stat
import struct

import image
import router
from verify import GPIO, TREE_SHA256, check, read_tree

HERE = image.HERE
ROOT = router.ROOT.parent/'fiber'
FILENAME = 'UF-WIFI-FIBER-RAM.uImage'
NAME = b'UF-WIFI FIBER RAM ONLY'
TREE = 'edcce58727b06170fd77b062f90145c4a4d0fe688b5535d3b18a9a59657f096d'
LUCI = 'usr/share/ucode/luci/'
SWITCH = (b'uf_fiber\0', b'laser-off\n', b'laser-on vlan=', b'fiber=v1 state=%s',
          b'UF-WIFI fiber line available, laser off until ordered\n')
BANNER = '\nUF-WIFI | Router in RAM | Laser off until ordered on the internet page\n' \
         'uf-check / uf-id status / uf-ap status / uf-gpon diagnose / uf-gpon identity\n\n'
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


def check_tree(dtb):
    """The bench tree plus the laser."""
    blob = image.TREE.read_bytes()
    check(image.sha(blob) == TREE_SHA256, 'Bench tree')
    base, tree = read_tree(blob), read_tree(dtb)
    take_laser(base, tree)
    check(tree == base, 'Board tree differs from the bench reference')
    check(image.sha(dtb) == TREE, 'Unexpected fiber tree')


def originals():
    return {LUCI+'template/ipoe.ut': router.overlay()[LUCI+'template/ipoe.ut'],
            LUCI+'controller/ufipoe.uc': (0o644, (HERE/'luci/ufipoe.uc').read_bytes())}


def overlay(base=None):
    """Files that differ from the router profile."""
    if base is None:
        base = originals()
    page = base[LUCI+'template/ipoe.ut'][1].decode()
    page = router.replace(page, '<div class="alert-message warning">Bench image in RAM. Keep the fiber disconnected.</div>',
                          '<div class="alert-message warning">Image in RAM. The laser starts off and turns off on reboot.</div>\n'
                          "{% include('laser', { url }); %}")
    page = router.replace(page, 'This option does not activate the fiber or register the ONU with the OLT.',
                          'Turn on the laser above so the ONU registers with the OLT.')
    orders = router.replace(base[LUCI+'controller/ufipoe.uc'][1].decode(), "    let action = http.formvalue('action');\n",
                            "    let action = http.formvalue('action');\n"
                            "    if (action === 'laser-on' || action === 'laser-off')\n"
                            "        return require('luci.uflaser').order(action, http.formvalue('pon_vid'),\n"
                            "            http.formvalue('pon_secret'), http.formvalue('pon_ready'));\n")
    return {
        'etc/banner': (0o644, BANNER.encode()),
        LUCI+'uflaser.uc': (0o644, (HERE/'fiber/uflaser.uc').read_bytes()),
        LUCI+'template/laser.ut': (0o644, (HERE/'fiber/laser.ut').read_bytes()),
        LUCI+'template/ipoe.ut': (0o644, page.encode()),
        LUCI+'controller/ufipoe.uc': (0o644, orders.encode()),
    }


def apply(files):
    """Turn the router profile's file list into this one, for ramfs.py."""
    for path, (mode, content) in overlay().items():
        files[path] = 'file', content, mode


def check_files(files):
    original = originals()
    for path, (mode, body) in overlay(original).items():
        check(files[path][:2] == (stat.S_IFREG | mode, body), 'Fiber file '+path)
    # The rest must pass the router profile's own checks. Give them their
    # originals only for the two files compared above.
    PARENT['check_files']({**files, **{path: (stat.S_IFREG | mode, body, None)
                                       for path, (mode, body) in original.items()}})


def check_image(blob, dtb):
    kernel, files = PARENT['check_router'](blob, dtb)
    check(all(text in kernel for text in SWITCH), 'Missing laser switch')
    return kernel, files


OWN = {'NAME': NAME, 'FILENAME': FILENAME, 'LABEL': 'RAM-only fiber router', 'check_files': check_files,
       'verify_tree': check_tree, 'check_router': check_image}
PARENT = {name: getattr(router, name) for name in OWN}


class identity:
    """Run the router profile's build and image checks for this image."""
    def __enter__(self):
        for name, value in OWN.items():
            setattr(router, name, value)

    def __exit__(self, *unused):
        for name, value in PARENT.items():
            setattr(router, name, value)


def build(linux, dtb, output):
    with identity():
        router.build(linux, dtb, output)


def verified_files(folder=ROOT):
    with identity():
        return router.verified_files(folder)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--build', type=Path, nargs=3, metavar=('LINUX', 'DTB', 'OUTPUT'), help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.build:
        build(*args.build)
    else:
        verified_files()
