# SPDX-License-Identifier: GPL-2.0-only
"""Compare the receive step of the ONU driver before and after openwrt/gpon/onu-receive.patch.

Runs on this computer and as a big-endian MIPS program, with the VLAN code of the pinned kernel.
"""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path
from driver_tools import CROSS, QEMU

ROOT = Path(__file__).resolve().parents[2]
GPON = ROOT/'openwrt/gpon'
WORK = ROOT/'work'
SOURCE = WORK/'uf-wifi-build/linux-6.18.68.tar.xz'
KERNEL = ('include/linux/etherdevice.h', 'include/linux/if_vlan.h', 'net/core/skbuff.c', 'net/ethernet/eth.c')


def section(text, start, end):
    at = text.index(start)
    return text[at:text.index(end, at) + len(end)]


def receive(text):
    """uf_rx_frame(), then uf_service_frame() up to and including uf_onu_receive()."""
    return section(text, 'static int uf_rx_frame(', '\n}\n') + section(
        text[text.index('static bool uf_service_frame('):], 'static bool uf_service_frame(', '\n}\n') + section(
        text, 'static bool uf_onu_receive(', '\n}\n')


class Receive(unittest.TestCase):
    @staticmethod
    def patch(stage, name):
        subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', 'onu.c', GPON/name], cwd=stage, check=True)

    @classmethod
    def setUpClass(cls):
        if not SOURCE.is_file():
            raise unittest.SkipTest('No kernel source here')
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.stage = stage = Path(tmp.name)
        subprocess.run(['tar', 'xJf', SOURCE, '-C', stage, '--strip-components=1', '--occurrence=1',
                        *('linux-6.18.68/' + path for path in KERNEL)], check=True)
        ether, vlan, skbuff, eth = ((stage/path).read_text() for path in KERNEL)
        (stage/'kernel_code.h').write_text(''.join((
            section(ether, 'static inline bool eth_proto_is_802_3(', '\n}\n'),
            section(ether, 'static inline void eth_skb_pkt_type(', '\n}\n'),
            section(ether, 'static inline struct ethhdr *eth_skb_pull_mac(', '\n}\n'),
            section(vlan, 'static inline bool eth_type_vlan(', '\n}\n'),
            section(vlan, 'static inline void vlan_set_encap_proto(', '\n}\n'),
            section(eth, '__be16 eth_type_trans(', '\n}\n'),
            section(skbuff, 'static struct sk_buff *skb_reorder_vlan_header(', '\n}\n'),
            section(skbuff, 'struct sk_buff *skb_vlan_untag(', '\n}\n'))))
        # The same order as in openwrt/build.sh.
        (stage/'onu.c').write_text((GPON/'rtl9607c_onu.c').read_text())
        cls.patch(stage, 'onu-management.patch')
        cls.patch(stage, 'onu-ipoe.patch')
        before = (stage/'onu.c').read_text()
        cls.patch(stage, 'onu-receive.patch')
        after = (stage/'onu.c').read_text()
        if 'skb->protocol = eth_type_trans(skb, onu->service.lower);' not in receive(before) or 'memmove' in receive(after):
            raise AssertionError('Unexpected receive path before or after patch')
        # The transmit half and the check of each frame stay as they were.
        for start in ('static int uf_tx_frame(', 'static bool uf_service_frame(', 'static bool uf_service_live_at(',
                      'static bool uf_service_bound(', 'static rx_handler_result_t uf_onu_rx_guard('):
            if section(before, start, '\n}\n') != section(after, start, '\n}\n'):
                raise AssertionError(f'Unexpected change to {start}')
        management = (GPON/'rtl9607c_management.h').read_text().replace('#ifdef __KERNEL__', '').rsplit('#endif', 1)[0]
        (stage/'sample.h').write_text(management + section(before, 'struct uf_vlan_sample {', '\n};\n'))
        (stage/'before.h').write_text(receive(before))
        (stage/'after.h').write_text(receive(after))
        cls.flags = ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-fno-strict-aliasing',
                     '-I', stage, '-I', GPON, Path(__file__).with_suffix('.c')]

    def test_same_frames(self):
        stage, flags = self.stage, self.flags
        subprocess.run(['cc', *flags, '-fsanitize=bounds,shift', '-fsanitize-undefined-trap-on-error',
                        '-o', stage/'host'], check=True)
        print(subprocess.run([stage/'host'], check=True, capture_output=True, text=True).stdout.strip())

    @unittest.skipUnless(CROSS.is_file() and QEMU.is_file(), 'No MIPS compiler or QEMU here')
    def test_same_frames_mips(self):
        stage, flags = self.stage, self.flags
        subprocess.run([CROSS, *flags, '-static', '-o', stage/'mips'], check=True,
                       env={**os.environ, 'STAGING_DIR': str(CROSS.parents[1])})
        print(subprocess.run([QEMU, stage/'mips'], check=True, capture_output=True, text=True).stdout.strip())


if __name__ == '__main__':
    unittest.main()
