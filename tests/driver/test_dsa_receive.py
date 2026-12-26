# SPDX-License-Identifier: GPL-2.0-only
"""Check openwrt/gpon/dsa-receive.patch: which way a frame from the switch goes."""
import subprocess, tempfile, unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT/'work/uf-wifi-build/linux-6.18.68.tar.xz'


class Receive(unittest.TestCase):
    def test_route(self):
        if not SOURCE.is_file():
            self.skipTest('No kernel source here')
        with tempfile.TemporaryDirectory() as name:
            stage = Path(name)
            # tar stops as soon as it has the file.
            subprocess.run(['tar', 'xJf', SOURCE, '-C', stage, '--strip-components=3', '--occurrence=1',
                            'linux-6.18.68/net/dsa/tag.c'], check=True)
            subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', 'tag.c', ROOT/'openwrt/gpon/dsa-receive.patch'],
                           cwd=stage, check=True)
            text = (stage/'tag.c').read_text()
            marker = 'dev_sw_netstats_rx_add(skb->dev, skb->len + ETH_HLEN);'
            start = text.index(marker) + len(marker)
            body = text[start:text.index('\n}\n', start)+3]
            self.assertIn('netif_receive_skb(skb);', body)
            self.assertIn('gro_cells_receive(&p->gcells, skb);', body)
            (stage/'receive.inc').write_text(body)
            subprocess.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-I', stage,
                            '-o', stage/'host', Path(__file__).with_suffix('.c')], check=True)
            print(subprocess.run([stage/'host'], check=True, capture_output=True, text=True).stdout.strip())


if __name__ == '__main__':
    unittest.main()
