# SPDX-License-Identifier: GPL-2.0-only
"""The pins of the laser chip's bus, the lock around the ring, and the bus patch."""
from pathlib import Path
import re
import subprocess as sp
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON

SOURCE = (GPON/'rtl9607c_fiber.c').read_text()


def function(name):
    start = re.search(rf'^\w[\w *]*\b{name}\([^;]*?\n\{{', SOURCE, re.M).start()
    return SOURCE[start:SOURCE.index('\n}\n', start) + 3]


WIRE = r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#define BIT(n) (1U << (n))
#define RTL9607_I2C_IND_CMD 0x10
static unsigned int now, ends, reads;
static bool fails;
static void fsleep(unsigned int us) { now += us; }
static int look(unsigned int reg, unsigned int *v)
{
	assert(reg == 0x110);
	*v = now < 50 || now >= ends ? 0 : BIT(2);
	if (now >= ends && fails) { *v |= BIT(3); fails = false; }
	reads++;
	return 0;
}
#define regmap_read_poll_timeout(map, reg, val, done, step, limit) ({ int e_; unsigned int t_ = 0; (void)(map); \
	for (;;) { e_ = look(reg, &(val)); if (e_ || (done)) break; \
		   if (t_ >= (limit)) { e_ = -ETIMEDOUT; break; } now += (step); t_ += (step); } e_; })
struct wire { int regmap; unsigned int reg_base; };
static int transfer(struct wire *i2c)
{
	unsigned int val;
	int ret;
#include "wire.inc"
	return 0;
}
int main(void)
{
	struct wire w = { 0, 0x100 };
	unsigned int i;

	for (i = 0; i < 40; i++) {
		now = 0; ends = 60 + 50 * i; fails = i & 1; reads = 0;
		assert(transfer(&w) == (i & 1 ? -EIO : 0) && now >= ends);
	}
	now = 0; ends = ~0U; fails = false;
	assert(transfer(&w) == -ETIMEDOUT);
	return 0;
}
'''

# A bus that gives no good answer for a while, on a simulated clock.
NOISE = r'''
#include <assert.h>
#include <errno.h>
#include <stddef.h>
typedef unsigned char u8;
#define UF_LDD_STAT 0x55
#define UF_FIBER_RESET 0x99U
enum { I2C_SMBUS_WRITE, I2C_SMBUS_READ, I2C_SMBUS_BYTE_DATA };
union i2c_smbus_data { u8 byte; };
struct i2c_adapter { int unused; };
struct uf_fiber { struct { struct { struct i2c_adapter *bus; } status; } line; };
static unsigned int now, quiet, calls;
static void usleep_range(unsigned int lo, unsigned int hi) { assert(lo < hi); now += lo; }
static int uf_gpio_result(int err) { return err; }
static int i2c_smbus_xfer(struct i2c_adapter *bus, unsigned int dev, int flags, char rw, unsigned int reg,
			  int size, union i2c_smbus_data *data)
{
	assert(bus && dev == UF_LDD_STAT && !flags && size == I2C_SMBUS_BYTE_DATA);
	assert((rw == I2C_SMBUS_READ && reg == 0x83) || (rw == I2C_SMBUS_WRITE && reg == UF_FIBER_RESET));
	calls++;
	now += 300;
	if (now - 300 < quiet)
		return -EIO;
	if (rw == I2C_SMBUS_READ)
		data->byte = 0x5a;
	return 0;
}
#include "byte.inc"
int main(void)
{
	struct i2c_adapter bus;
	struct uf_fiber f = { { { &bus } } };
	u8 v;

	for (quiet = 0; quiet <= 3000; quiet += 50) {
		now = calls = v = 0;
		assert(!uf_fiber_byte(&f, I2C_SMBUS_READ, UF_LDD_STAT, 0x83, &v) && v == 0x5a);
		assert(quiet || calls == 1);
	}
	quiet = ~0U;
	now = calls = 0;
	assert(uf_fiber_byte(&f, I2C_SMBUS_READ, UF_LDD_STAT, 0x83, &v) == -EIO && now < 10000);
	/* The reset is never sent twice. */
	calls = 0;
	assert(uf_fiber_byte(&f, I2C_SMBUS_WRITE, UF_LDD_STAT, UF_FIBER_RESET, &v) == -EIO && calls == 1);
	return 0;
}
'''


class Pins(unittest.TestCase):
    def test_noise_on_the_bus(self):
        """A disturbance of 3 ms ends neither a start nor the service."""
        tries = re.search(r'^#define UF_FIBER_TRIES\s.*$', SOURCE, re.M).group()
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder)/'byte.inc').write_text(tries + '\n' + function('uf_fiber_byte'))
            sp.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-I', folder, '-x', 'c', '-',
                    '-o', folder+'/test'], input=NOISE, text=True, check=True)
            sp.run([folder+'/test'], check=True)

    def test_cases(self):
        with tempfile.TemporaryDirectory() as folder:
            values = re.findall(r'^#define UF_FIBER_(?:MODE|BUS|ROUTE)\s.*$', SOURCE, re.M)
            self.assertEqual(len(values), 3)
            (Path(folder)/'pins.inc').write_text('\n'.join(values) + '\n' + function('uf_fiber_pins'))
            sp.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                    '-fsanitize-undefined-trap-on-error', '-I', folder, Path(__file__).with_suffix('.c'),
                    '-o', folder+'/test'], check=True)
            sp.run([folder+'/test'], check=True)

    def test_order_of_the_opening(self):
        """The pins come before anything can use the chip, and go back last."""
        body = function('uf_fiber_describe')
        self.assertLess(body.index('uf_fiber_pins(f)'), body.index('.witness = uf_fiber_witness'))
        self.assertIn('pinctrl_put(f->pins)', function('uf_fiber_forget'))

    def test_ring_is_read_under_the_lock(self):
        body = function('uf_fiber_describe')
        self.assertEqual(SOURCE.count('rtl9607c_gmac_data_port('), 1)
        before = body[:body.index('rtl9607c_gmac_data_port(')]
        self.assertGreater(before.rindex('rtnl_lock();'), before.rfind('rtnl_unlock();'))

    def test_gem_reader_and_deadline(self):
        body = function('uf_fiber_describe')
        self.assertLess(body.index('!!board->gem != !!board->gem_interval_ns'), body.index('uf_fiber_pins(f)'))
        queues = body.split('.queues = {', 1)[1].split('\n\t\t},', 1)[0]
        self.assertIn('.gem = board->gem,', queues)
        self.assertIn('.interval_ns = board->gem_interval_ns,', queues)
        opening = function('uf_fiber_open')
        enabled = opening.index('c->net.allow_olt_config = !board->gem;')
        self.assertLess(opening.index('uf_uplink_open('), enabled)
        self.assertGreater(opening.rindex('rtnl_lock();', 0, enabled), opening.rindex('rtnl_unlock();', 0, enabled))

    def test_bus_end_and_missing_answer(self):
        """BUSY shows late, and a reading clears FAIL. Neither may pass for a good transfer."""
        patch = (GPON/'i2c.patch').read_text().split('\n@@', 1)[1].split('\n')[1:]
        code = '\n'.join(line[1:] for line in patch if line[:1] in ('+', ' '))
        code = code[code.index('\t/* The RTL9607C shows BUSY'):code.index('\tif (!xfer->write)')]
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder)/'wire.inc').write_text(code)
            sp.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-I', folder, '-x', 'c', '-',
                    '-o', folder+'/test'], input=WIRE, text=True, check=True)
            sp.run([folder+'/test'], check=True)
        build = (GPON.parent/'build.sh').read_text()
        self.assertIn('if [[ $laser ]]; then patch --batch --fuzz=0 "$ROOT/wire.c" < "$here/gpon/i2c.patch"; fi', build)


if __name__ == '__main__':
    unittest.main()
