# SPDX-License-Identifier: GPL-2.0-only
"""Check openwrt/gpon/fastpath.patch against the original kernel code, on this
computer and as a MIPS program."""
import os, re, subprocess, tempfile, unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT/'work'
SOURCE = WORK/'uf-wifi-build/linux-6.18.68.tar.xz'
CROSS = WORK/'openwrt/out/toolchain/bin/mips-openwrt-linux-musl-gcc'
QEMU = Path(os.environ.get('UF_QEMU_MIPS', WORK/'emulation/usr/bin/qemu-mips-static'))
PATCHED = ['net/core/dev.c', 'net/netfilter/nf_flow_table_core.c', 'net/netfilter/nf_flow_table_ip.c']
HEADERS = ['include/linux/jhash.h', 'include/linux/netdevice.h', 'include/linux/skbuff.h',
           'include/net/netfilter/nf_flow_table.h']


def block(text, start):
    """The definition that begins with this line, up to its closing brace."""
    found = re.findall(r'^' + re.escape(start) + r'.*?^\}[^\n]*\n', text, re.M | re.S)
    # Skip prototypes, which run into the next definition.
    found = [part for part in found if ';' not in part[:part.index('{')]]
    if len(found) != 1:
        raise AssertionError(f'{start!r} appears {len(found)} times')
    return found[0]


class FastPath(unittest.TestCase):
    def test_same_result(self):
        if not SOURCE.is_file():
            self.skipTest('No kernel source here')
        with tempfile.TemporaryDirectory() as name:
            stage = Path(name)
            # tar stops as soon as it has every file.
            subprocess.run(['tar', 'xJf', SOURCE, '-C', stage, '--strip-components=1', '--occurrence=1',
                            *[f'linux-6.18.68/{file}' for file in PATCHED + HEADERS]], check=True)
            old = {file: (stage/file).read_text() for file in PATCHED + HEADERS}
            subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', '-p1', '-i', ROOT/'openwrt/gpon/fastpath.patch'],
                           cwd=stage, check=True)
            dev, core, ip = [(stage/file).read_text() for file in PATCHED]

            # Neither family may go back to clearing the whole tuple, and no
            # other user of the hash may stay on the old one.
            self.assertEqual(ip.count('\tnf_flow_tuple_init(&tuple);\n'), 2)
            self.assertNotIn('struct flow_offload_tuple tuple = {}', ip)
            self.assertNotIn('jhash(', core)
            self.assertNotIn('memcmp(', core)

            table, netdevice, skbuff = (old[f] for f in (HEADERS[3], HEADERS[1], HEADERS[2]))
            (stage/'tuple.inc').write_text(
                '#define NF_FLOW_TABLE_ENCAP_MAX ' +
                re.search(r'^#define NF_FLOW_TABLE_ENCAP_MAX\s+(\d+)$', table, re.M)[1] + '\n' +
                block(table, 'struct flow_offload_tuple {') +
                block(ip, 'static void nf_flow_tuple_init(') +
                block(core, 'static u32 flow_offload_tuple_hash(') +
                block(core, 'static bool flow_offload_tuple_equal('))
            (stage/'features.inc').write_text(
                block(skbuff, 'static inline bool skb_needs_linearize(') +
                block(netdevice, 'static inline bool netif_needs_gso(') +
                block(dev, 'static struct sk_buff *validate_xmit_vlan(') +
                block(dev, 'static bool skb_needs_features('))
            (stage/'nat.inc').write_text(
                'static inline ' + block(core, 'void nf_flow_snat_port(') +
                'static inline ' + block(core, 'void nf_flow_dnat_port(') +
                block(ip, 'static void nf_flow_nat_ip('))
            start = 'static struct sk_buff *validate_xmit_skb('
            (stage/'old.inc').write_text(block(old['net/core/dev.c'], start).replace(start, start.replace('_skb(', '_old(')))
            (stage/'new.inc').write_text(block(dev, start))
            for stub in ('linux/bitops.h', 'linux/unaligned.h'):
                (stage/'stub'/stub).parent.mkdir(parents=True, exist_ok=True)
                (stage/'stub'/stub).write_text('')
            (stage/'stub/linux/jhash.h').write_text(old[HEADERS[0]])

            flags = ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-sign-compare', '-fno-strict-aliasing',
                     '-I', stage, '-I', stage/'stub', Path(__file__).with_suffix('.c')]
            subprocess.run(['cc', *flags, '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error', '-o', stage/'host'], check=True)
            print(subprocess.run([stage/'host'], check=True, capture_output=True, text=True).stdout.strip())
            if not (CROSS.exists() and QEMU.exists()):
                self.skipTest('No MIPS compiler or QEMU here')
            subprocess.run([CROSS, *flags, '-static', '-o', stage/'mips'], check=True,
                           env={**os.environ, 'STAGING_DIR': str(CROSS.parents[1])})
            print(subprocess.run([QEMU, stage/'mips'], check=True, capture_output=True, text=True).stdout.strip())


if __name__ == '__main__':
    unittest.main()
