# SPDX-License-Identifier: GPL-2.0-only
"""Memory choices of the images that share the connection. Needs no built image."""
import lzma
from pathlib import Path
import re
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import ROOT, kernel_options
import image
import router
import wan
from verify import get_initramfs, read_tree

DIRECT = 512 * 1024**2		# KSEG0, what a 32-bit MIPS kernel reaches without a mapping
UPSTREAM = b'''# OpenWrt
net.netfilter.nf_conntrack_acct=1
net.netfilter.nf_conntrack_checksum=0
net.netfilter.nf_conntrack_tcp_timeout_established=7440
'''


class Limits(unittest.TestCase):
    def memory(self):
        source = (ROOT/'openwrt/uf-wifi.dts').read_text()
        reg, = re.findall(r'memory@0\s*\{\s*reg\s*=\s*<([^>]+)>;', source)
        base, size = (int(cell, 0) for cell in reg.split())
        if image.BOARD.exists():
            compiled = read_tree(image.BOARD.read_bytes())['/memory@0']['reg']
            self.assertEqual(struct.unpack('>II', compiled), (base, size))
        return base, size

    def test_embedded_archive_after_false_signatures(self):
        data = b'070701' + bytes(1024)
        wrong = lzma.compress(data, check=lzma.CHECK_CRC64)
        prefix = b'kernel\xfd7zXZ\0invalid' + wrong
        with self.assertRaisesRegex(ValueError, 'no embedded XZ'):
            get_initramfs(prefix)
        archive = lzma.compress(data, check=lzma.CHECK_CRC32)
        self.assertEqual(get_initramfs(prefix + archive + b'trailer'), data)

    def test_all_memory_is_direct(self):
        # Without HIGHMEM the kernel would silently ignore anything above.
        base, size = self.memory()
        self.assertLessEqual(base + size, DIRECT)
        # Every board tree starts from that one and leaves the memory alone.
        for name in ('wan/uf-wifi-wan.dts', 'wan/flash.dtsi', 'fiber/uf-wifi-fiber.dts', 'fiber/uf-wifi-bank.dts'):
            self.assertNotIn('memory@', (ROOT/'openwrt'/name).read_text(), name)

    def test_no_high_memory(self):
        self.assertIn(' -d HIGHMEM', kernel_options('router'))
        self.assertEqual((ROOT/'openwrt/build.sh').read_text().count('HIGHMEM'), 1)
        # The configuration that build.sh starts from still has it.
        self.assertIn('CONFIG_HIGHMEM=y', (ROOT/'openwrt/kernel.config').read_text().splitlines())
        for check in (router.check_config, wan.check_config):
            with self.assertRaises(ValueError):
                check((ROOT/'openwrt/kernel.config').read_bytes())

    def test_accounting(self):
        body = router.limits(UPSTREAM)
        self.assertEqual(body, UPSTREAM.replace(b'acct=1', b'acct=0') + router.ROOM)
        for wrong in (b'', body, UPSTREAM[:-1], UPSTREAM + router.ROOM, UPSTREAM * 2, UPSTREAM.replace(b'net.netfilter.nf_conntrack_acct', b'# net.x')):
            with self.assertRaises(ValueError):
                router.limits(wrong)

    def test_room_for_connections(self):
        # The size of the kernel's own table for this RAM, from nf_conntrack_core.c.
        _, size = self.memory()
        values = dict(line.split(b'=') for line in router.limits(UPSTREAM).splitlines() if b'=' in line)
        limit, buckets = (int(values[b'net.netfilter.nf_conntrack_'+name]) for name in (b'max', b'buckets'))
        self.assertGreaterEqual(limit, 4 * (size // 16384 // 4))
        # One list per connection keeps the lookups short.
        self.assertGreaterEqual(buckets, limit)

    def test_no_redirects(self):
        body = b'net.ipv4.ip_forward=0\n'
        self.assertEqual(router.steady(body), body + router.STEADY)
        # Linux takes a redirect if one of the two flags allows it on a link that does not forward.
        self.assertCountEqual(router.STEADY.splitlines(), [b'net.ipv4.conf.all.accept_redirects=0',
                                                           b'net.ipv4.conf.default.accept_redirects=0'])
        for wrong in (b'', body[:-1], router.steady(body), body + b'net.ipv4.conf.all.accept_redirects=1\n'):
            with self.assertRaises(ValueError):
                router.steady(wrong)

    def test_nothing_needs_the_counts(self):
        # A counter in the rules or the fast path would need them back.
        for name in ('gpon/uf-router', 'gpon/uf-ppp', 'gpon/uf-ipoe', 'wan/uf-wan'):
            self.assertIsNone(re.search(r'\bcounter\b|\bct (bytes|packets|avgpkt)\b|\bquota\b',
                                        (ROOT/'openwrt'/name).read_text()), name)


if __name__ == '__main__':
    unittest.main()
