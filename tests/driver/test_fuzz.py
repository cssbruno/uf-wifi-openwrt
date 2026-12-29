# SPDX-License-Identifier: GPL-2.0-only
"""Fuzz what the provider sends: PLOAM, OMCI, GEM and VLAN tables, key exchange. Fixed seeds, no hardware."""
import os, shutil, subprocess, sys, tempfile, unittest
from pathlib import Path
from driver_tools import CROSS, QEMU

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, ROOT, TESTS, router_controller, router_last
from test_shared import section

DRIVER = TESTS/'driver'
FLAGS = ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error']


def prepare(folder, source=GPON):
    """The driver's code as the router images have it, without the kernel headers."""
    for path in (*source.glob('*.h'), source/'onu_activation.c', source/'rtl9607c_rxtx.c',
                 source/'rtl9607c_controller.c', source/'rtl9607c_onu.c'):
        shutil.copy(path, folder)
    subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', 'rtl9607c_bridge.h', source/'tag-rows.patch'],
                   cwd=folder, check=True)
    subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', '-p1', '-i', source/'olt-answers.patch'],
                   cwd=folder, check=True)
    router_controller(folder, source)
    for name in 'onu-management', 'onu-ipoe', 'onu-receive':
        subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', 'rtl9607c_onu.c', source/(name+'.patch')],
                       cwd=folder, check=True)
    router_last(folder)
    data, owner = ((folder/name).read_text() for name in ('rtl9607c_data.h', 'rtl9607c_controller.h'))
    line, controller = (folder/'rtl9607c_rxtx.c').read_text(), (folder/'rtl9607c_controller.c').read_text()
    (folder/'line_types.h').write_text(section(data, 'enum uf_encryption {', 'struct uf_pon_provider {')
                                       + section(owner, 'enum uf_tx_order {', '/* A pass runs every')
                                       + section(owner, 'struct uf_stream {', 'struct uf_controller {'))
    (folder/'tables_code.h').write_text(
        (source/'rtl9607c_tables.c').read_text().split('#include "rtl9607c_data.h"', 1)[1])
    (folder/'line_code.h').write_text(
        section(controller, 'static bool uf_ctl_live_at(', '/* One read-only snapshot under RTNL.')
        + section(controller, 'static int uf_ctl_queues(', '/* Only a refusal before or at reserve()')
        + section(controller, 'int uf_ctl_popup_pause(', '/* Called after the software queues')
        + section(line, '#define TOP_MASK', '/* Called without RTNL.')
        + section(line, 'int uf_guard_trip(', '/* No bus transaction or staging')
        + section(line, 'int uf_rxtx_check(', 'static int check_mask(')
        + section(line, '/* Without multiframe sync', 'static void next_check(')
        + section(controller, 'static int uf_ctl_dequeue(', 'static int uf_ack_ready(')
        + section(controller, 'static int uf_ctl_drain(', 'static void uf_ctl_detach(')
        + section(controller, 'int uf_ctl_begin(', 'static void uf_ctl_disconnect('))


def build(folder, compiler='cc', extra=()):
    """The other protocol tests are linked in. Their messages are the corpus."""
    env = {**os.environ, 'STAGING_DIR': str(CROSS.parents[1])}
    flags = [*FLAGS, *extra, '-I', folder, '-I', ROOT/'openwrt/wan', '-I', DRIVER, '-I', TESTS]
    objects = []
    for name in ('activation', 'keys', 'oam'):
        objects.append(folder/f'{name}.o')
        subprocess.run([compiler, *flags, f'-Dmain={name}_main', '-c', DRIVER/f'test_{name}.c', '-o', objects[-1]],
                       env=env, check=True)
    subprocess.run([compiler, *flags, DRIVER/'test_fuzz.c', DRIVER/'test_fuzz_line.c', folder/'onu_activation.c',
                    *objects, '-Wl,--wrap=uf_activation_rx', '-o', folder/'fuzz'], env=env, check=True)
    return folder/'fuzz'


class TestFuzz(unittest.TestCase):
    def test_provider_input(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            prepare(folder)
            subprocess.run([build(folder)], check=True, timeout=120)

    def test_provider_input_mips(self):
        if not (CROSS.is_file() and QEMU.is_file()):
            self.skipTest('No MIPS compiler or QEMU here')
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            prepare(folder)
            subprocess.run([QEMU, build(folder, CROSS, ['-static'])], check=True, timeout=300)

    def test_priority(self):
        """Not random: 802.1p with the same headers, those of the router images."""
        self.check_priority('cc', [], [])

    def test_priority_mips(self):
        if not (CROSS.is_file() and QEMU.is_file()):
            self.skipTest('No MIPS compiler or QEMU here')
        self.check_priority(CROSS, ['-static'], [QEMU])

    def check_priority(self, compiler, extra, run):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            prepare(folder)
            shutil.copy(GPON/'rtl9607c_fiber.c', folder)
            onu = (folder/'rtl9607c_onu.c').read_text()
            (folder/'stamp_code.h').write_text(section(onu, 'static void uf_service_priority(',
                                                       'static netdev_tx_t uf_onu_xmit('))
            # After the frame is private and has its switch tag, before anyone else gets it.
            self.assertRegex(onu, r'goto drop;\n\tuf_service_priority\(onu, skb\);\n\tskb->dev = lower;')
            subprocess.run([compiler, *FLAGS, *extra, '-I', folder, '-I', ROOT/'openwrt/wan', '-I', DRIVER, '-I', TESTS,
                            DRIVER/'test_priority.c', folder/'onu_activation.c', '-o', folder/'priority'],
                           env={**os.environ, 'STAGING_DIR': str(CROSS.parents[1])}, check=True)
            subprocess.run([*run, folder/'priority'], check=True, timeout=60)


if __name__ == '__main__':
    unittest.main()
