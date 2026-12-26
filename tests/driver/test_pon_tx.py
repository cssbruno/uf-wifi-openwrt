# SPDX-License-Identifier: GPL-2.0-only
"""Compare the ring with and without openwrt/gpon/pon-tx.patch, on this computer and as MIPS programs."""
import hashlib, os, subprocess, sys, tempfile, unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import router_driver

ROOT = Path(__file__).resolve().parents[2]
GPON = ROOT/'openwrt/gpon'
WORK = ROOT/'work'
CROSS = WORK/'openwrt/out/toolchain/bin/mips-openwrt-linux-musl-gcc'
QEMU = Path(os.environ.get('UF_QEMU_MIPS', WORK/'emulation/usr/bin/qemu-mips-static'))
RULES = r'''
/* Every stream, tag word and type against the undivided rule. */
#define main ring_main
#include "test_pon_tx.c"
#undef main
static unsigned int accepted, checked;
static void compare(u8 *f, u32 len, struct uf_gmac_data_binding *b)
{
	struct uf_gmac_data_key key = {};
	int old = uf_gmac_data_frame(f, len, b->sid, &b->vlans);
	int new = uf_gmac_data_key(&key, f, len);

	if (!new)
		new = uf_gmac_data_granted(&key, b);
	assert(!old == !new && (old == new || (old == -EACCES && new == -EMSGSIZE)));
	checked++;
	accepted += !old;
}
int main(void)
{
	static const u32 lengths[] = { 0, 59, 67, 68, 1522, 1523, 1526, 1527 };
	static const u16 types[] = { 0x0800, 0x8100, 0x88a8, 0x8864, 0x0081, 0x8899 };
	u8 f[2048] = {};
	generation = 2; /* native and three VLANs */
	bind_service(generation);
	struct uf_gmac_data_binding *b = &ring.data;
	for (u32 sid = 0; sid <= UF_MAX_SID; sid++) {
		b->sid = sid;
		for (u32 tag = 0; tag <= UF_MAX_SID; tag++) {
			uf_tag_tx(f + 12, tag);
			compare(f, 68, b);
		}
		uf_tag_tx(f + 12, sid);
		for (u32 bit = 0; bit < 64; bit++) {
			f[12 + bit / 8] ^= 1 << bit % 8;
			compare(f, 68, b);
			f[12 + bit / 8] ^= 1 << bit % 8;
		}
	}
	for (u32 n = 0; n < 8; n++)
		for (u32 outer = 0; outer < 6; outer++)
			for (u32 inner = 0; inner < 6; inner++)
				for (u32 tci = 0; tci < 65536; tci++) {
					f[20] = types[outer] >> 8, f[21] = types[outer];
					f[22] = tci >> 8, f[23] = tci;
					f[24] = types[inner] >> 8, f[25] = types[inner];
					compare(f, lengths[n], b);
				}
	(void)ring_main;
	printf("PON admission: %u frames, %u accepted by both rules.\n", checked, accepted);
	return !accepted;
}
'''


def section(source, start, end):
    pos = source.index(start)
    return source[pos:source.index(end, pos)]


class PonTransmit(unittest.TestCase):
    BEFORE = {'plain': 'pon-tx', 'patched': 'gmac-queue'}

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.stage = Path(self.tmp.name)
        for name in ('plain', 'patched'):
            (self.stage/name).mkdir()
        for name, before in self.BEFORE.items():
            router_driver(self.stage/name, before)
        self.onu, self.patched_onu = ((self.stage/name/'rtl9607c_onu.c').read_text() for name in ('plain', 'patched'))
        for name in ('plain', 'patched'):
            text = (self.stage/name/'rtl9607c_dma.h').read_text()
            (self.stage/name/'pon_tx_ring.h').write_text(
                section((GPON/'rtl9607c_data.h').read_text(), 'struct uf_gmac_omcc_tx {', 'int uf_read_saved_profile(')
                + section(text, 'static inline void uf_gmac_count(', 'static inline bool uf_gmac_rx_dimensions(')
                + section(text, 'struct uf_gmac_tx_desc {', '/* One shared in-band RX ring'))
            (self.stage/name/'pon_tx_send.h').write_text(
                section(text, '/* One doorbell starts the engine', 'static inline int uf_gmac_port_reserve('))

    def build(self, compiler, name, source, *flags):
        binary = self.stage/f'{Path(compiler).name}-{name}'
        subprocess.run([compiler, '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', *flags,
                        '-I', self.stage/name.split('.')[0], '-I', GPON, '-I', Path(__file__).parent, source,
                        '-o', binary], check=True, env={**os.environ, 'STAGING_DIR': str(CROSS.parents[1])})
        return binary

    def compare(self, compiler, runner, *flags):
        """Both headers have to print the same story, and the patched one reads less."""
        source = Path(__file__).with_suffix('.c')
        digests = []
        for name in ('plain', 'patched'):
            binary = self.build(compiler, name, source, *flags, *(['-DUF_PATCHED'] if name == 'patched' else []))
            done = subprocess.run([*runner, binary], check=True, capture_output=True, timeout=60)
            digests.append((hashlib.sha256(done.stdout).hexdigest(), done.stdout.count(b'\n'), done.stderr))
        self.assertGreater(digests[0][1], 400000)
        self.assertEqual(digests[0], digests[1])
        print(digests[0][2].decode().strip())
        rules = self.stage/'rules.c'
        rules.write_text(RULES)
        binary = self.build(compiler, 'patched.rules', rules, *flags)
        print(subprocess.run([*runner, binary], check=True, capture_output=True, text=True, timeout=60).stdout.strip())

    def test_host(self):
        self.compare('cc', [], '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error')

    def test_mips(self):
        if not (CROSS.exists() and QEMU.exists()):
            self.skipTest('No MIPS compiler or QEMU here')
        self.compare(CROSS, [QEMU], '-static')

    def test_order_of_the_stop(self):
        # Without a queue lock, the grace period of the RX handler is what waits
        # for a sender. It has to come after the stop and before the release.
        self.assertNotIn('lltx', self.onu)
        self.assertEqual(self.patched_onu.count('ndev->lltx = true;'), 1)
        stop = section(self.patched_onu, 'static int uf_onu_stop(', '\n}\n')
        steps = [stop.index(text) for text in ('netif_tx_disable(ndev);', 'netdev_rx_handler_unregister(lower);',
                                              'uf_onu_release(onu, UF_TABLES_OWNED);', 'memset(&onu->service')]
        self.assertEqual(steps, sorted(steps))


if __name__ == '__main__':
    unittest.main()
