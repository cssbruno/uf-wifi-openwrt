// SPDX-License-Identifier: GPL-2.0-only
#ifdef __KERNEL__
/* Kbuild compiles this object for MIPS without linking it into the RAM
 * kernel. Force code generation for the entire optional board API. */
#include "rtl9607c_supply_gpio.h"
#define CHECK_GPIO_API(fn) static typeof(fn) * const __used keep_##fn = fn
CHECK_GPIO_API(uf_gpio_bind);
CHECK_GPIO_API(uf_gpio_powered);
CHECK_GPIO_API(uf_gpio_inhibited);
CHECK_GPIO_API(uf_gpio_calibration_check);
CHECK_GPIO_API(uf_gpio_assert_inhibit);
CHECK_GPIO_API(uf_gpio_cut);
CHECK_GPIO_API(uf_gpio_power);
#else
#include "test_gpio_model.h"

static unsigned int rejected;
static void reject(struct uf_supply_config cfg)
{
	struct uf_supply_gpio s = {0};

	assert(uf_gpio_bind(&s, &cfg) < 0 && !s.bound && !sim.writes);
	assert(uf_gpio_power(&s, true, 50000) == -ENODEV && !sim.writes);
	assert(uf_gpio_power(&s, false, 0) == -ENODEV && !sim.writes);
	rejected++;
}

static void check_wiring(void)
{
	struct uf_supply_config cfg;

	for (unsigned int i = 0; i < UF_GPIO_COUNT; i++) {
		cfg = config(0);
		cfg.pin[i] = NULL;
		reject(cfg);
		cfg.pin[i] = (struct gpio_desc *)(uintptr_t)-EIO;
		reject(cfg);
		cfg = config(0);
		cfg.active[i] = UF_GPIO_UNKNOWN;
		reject(cfg);
		cfg.active[i] = UF_GPIO_LOW;
		reject(cfg);
		cfg = config(0);
		pins[i].slow = 1;
		reject(cfg);
		pins[i].slow = 0;
		pins[i].input ^= 1;
		reject(cfg);
		pins[i].input = -EIO;
		reject(cfg);
		for (unsigned int j = 0; j < i; j++) {
			cfg = config(0);
			cfg.pin[i] = cfg.pin[j];
			reject(cfg);
		}
	}
	cfg = config(0);
	cfg.poll_us = 0;
	reject(cfg);
	cfg = config(0);
	cfg.rise_us = 2;
	reject(cfg);
	cfg = config(0);
	cfg.fall_us = 2;
	reject(cfg);
	cfg = config(0);
	pins[UF_GPIO_POWERED].physical = 1;
	reject(cfg);
	cfg = config(0);
	pins[UF_GPIO_INHIBITED].physical = 0;
	reject(cfg);
	cfg = config(0);
	sim.drop = 3;
	reject(cfg);
	assert(rejected == 40);
}

static void check_cycle(unsigned int mask, unsigned int lag)
{
	struct uf_supply_gpio s = bound(mask);

	sim.lag = lag;
	assert(!uf_gpio_power(&s, true, 50000));
	assert(sim.waits == lag && sim.writes == 1 && !uf_gpio_powered(&s, true));
	assert(pins[UF_GPIO_POWER].physical == !pins[UF_GPIO_POWER].low);
	assert(!uf_gpio_assert_inhibit(&s));
	assert(pins[UF_GPIO_INHIBIT].physical == !pins[UF_GPIO_INHIBIT].low);
	sim.waits = 0;
	assert(!uf_gpio_power(&s, false, 0));
	assert(sim.waits == lag && sim.writes == 3 && !uf_gpio_powered(&s, false));
	assert(pins[UF_GPIO_POWER].physical == pins[UF_GPIO_POWER].low);
}

static void check_read_errors(void)
{
	static const int errors[] = { -EIO, -ENOLINK, 2 };

	for (unsigned int i = 1; i <= 6; i++) {
		for (unsigned int j = 0; j < 3; j++) {
			struct uf_supply_gpio s = bound(5);

			sim.fail_read = i;
			sim.error = errors[j];
			assert(uf_gpio_power(&s, true, 50000) == (sim.error < 0 ? sim.error : -EIO));
			assert(sim.writes == (i > 3) && sim.reads == i && !sim.waits);
			assert(!uf_gpio_assert_inhibit(&s) && !uf_gpio_power(&s, false, 0));
			assert(!uf_gpio_powered(&s, false));
		}
		struct uf_supply_gpio s = bound(0);
		sim.late = i;
		assert(uf_gpio_power(&s, true, 50000) == -ETIMEDOUT);
		assert(sim.writes == (i > 3));
		assert(!uf_gpio_power(&s, false, 0));
	}
}

static void check_faults(void)
{
	struct uf_supply_gpio s = bound(0);

	assert(uf_gpio_power(&s, true, 0) == -ETIMEDOUT);
	assert(uf_gpio_power(&s, true, sim.now) == -ETIMEDOUT && !sim.writes);
	pins[UF_GPIO_POWERED].input = 0;
	assert(uf_gpio_power(&s, true, 50000) == -EINVAL && !sim.writes);
	s = bound(1);
	sim.lag = 3;
	assert(uf_gpio_power(&s, true, sim.now + 5000) == -ETIMEDOUT);
	assert(sim.waits == 2 && sim.now == 15000);
	s = bound(2);
	sim.lag = 5;
	assert(uf_gpio_power(&s, true, 50000) == -ETIMEDOUT);
	assert(sim.waits == 4 && sim.now == 20000);
	s = bound(3);
	assert(!uf_gpio_power(&s, true, 50000));
	sim.lag = 5;
	assert(uf_gpio_power(&s, false, 0) == -ETIMEDOUT);
	assert(sim.writes == 2 && sim.now == 20000 && !uf_gpio_powered(&s, true));
	for (unsigned int i = 0; i < 2; i++) {
		s = bound(i);
		sim.lag = 3;
		sim.stopped = i;
		sim.reverse = !i;
		assert(uf_gpio_power(&s, true, 50000) == -ETIMEDOUT && sim.waits == 1);
	}
	s = bound(0);
	sim.drop = 6;
	sim.lag = 2;
	assert(uf_gpio_power(&s, true, 50000) == -ENOLINK && sim.waits == 1);
	assert(!uf_gpio_power(&s, false, 0) && sim.writes == 2);
	s = bound(9);
	sim.fail_write = 1;
	sim.error = -ENXIO;
	assert(uf_gpio_power(&s, true, 50000) == -ENXIO && !uf_gpio_powered(&s, true));
	assert(!uf_gpio_assert_inhibit(&s) && !uf_gpio_power(&s, false, 0));
	s = bound(13);
	assert(!uf_gpio_power(&s, true, 50000));
	sim.fail_write = 2;
	sim.error = 1;
	assert(uf_gpio_assert_inhibit(&s) == -EIO);
	assert(!uf_gpio_power(&s, false, 0) && !uf_gpio_powered(&s, false));
	assert(uf_gpio_assert_inhibit(&s) == -EIO && sim.writes == 4);
	assert(uf_gpio_power(&s, true, 50000) == -EIO && sim.writes == 4);
	s = bound(6);
	assert(!uf_gpio_power(&s, true, 50000));
	sim.fail_read = sim.reads + 1;
	sim.error = -ENXIO;
	assert(uf_gpio_assert_inhibit(&s) == -ENXIO);
	assert(uf_gpio_inhibited(&s) == -ENXIO);
	assert(!uf_gpio_power(&s, false, 0) && !uf_gpio_powered(&s, false));
	assert(uf_gpio_power(&s, true, 50000) == -ENXIO && sim.writes == 3);
}

static void check_calibration(unsigned int mask)
{
	struct uf_supply_gpio s = bound(mask);
	const u64 end = 50000;

	assert(uf_gpio_calibration_check(&s, end) == -ESTALE && !sim.reads);
	assert(!uf_gpio_power(&s, true, end));
	assert(!uf_gpio_calibration_check(&s, end));
	assert(uf_gpio_calibration_check(&s, end + 1) == -ESTALE);
	assert(uf_gpio_calibration_check(&s, end) == -ESTALE);
	assert(!uf_gpio_power(&s, false, 0));
	for (unsigned int fault = 0; fault < 9; fault++) {
		s = bound(mask);
		assert(!uf_gpio_power(&s, true, end));
		assert(!uf_gpio_calibration_check(&s, end));
		switch (fault) {
		case 0: sim.now = end; break;
		case 1: sim.now--; break;
		case 2: sim.late = sim.reads + 3; break;
		case 3: sim.drop = sim.reads + 2; break;
		case 4: pins[UF_GPIO_POWERED].physical ^= 1; break;
		case 5: assert(!uf_gpio_assert_inhibit(&s)); break;
		default: sim.fail_read = sim.reads + fault - 5; sim.error = -ENXIO;
		}
		assert(uf_gpio_calibration_check(&s, end) ==
		       (fault < 3 ? -ETIMEDOUT : fault < 5 ? -ENOLINK :
		        fault == 5 ? -ESTALE : -ENXIO));
		assert(uf_gpio_calibration_check(&s, end) == -ESTALE);
		assert(!uf_gpio_assert_inhibit(&s));
		assert(!uf_gpio_power(&s, false, 0));
		assert(uf_gpio_calibration_check(&s, end) == -ESTALE);
	}
	s = bound(mask);
	sim.fail_write = 1;
	sim.error = -ENXIO;
	assert(uf_gpio_power(&s, true, end) == -ENXIO && sim.desired);
	assert(uf_gpio_calibration_check(&s, end) == -ESTALE);
	assert(!uf_gpio_power(&s, false, 0));
}

/* Without RTNL. One write to one pin, no field changed, even if it fails. */
static void check_cut(unsigned int mask, int error)
{
	struct uf_supply_gpio s = bound(mask), empty = {0};
	unsigned char before[sizeof(s)];
	unsigned int writes = sim.writes;

	uf_gpio_cut(NULL);
	uf_gpio_cut(&empty);
	assert(sim.writes == writes);
	if (error) {
		sim.fail_write = sim.writes + 1;
		sim.error = error;
	}
	memcpy(before, &s, sizeof(s));
	uf_gpio_cut(&s);
	assert(sim.writes == writes + 1 && !memcmp(&s, before, sizeof(s)));
	assert(error || !uf_gpio_sample(&s.wiring, UF_GPIO_INHIBITED, true));
}

int main(void)
{
	check_wiring();
	for (unsigned int mask = 0; mask < 16; mask++) {
		check_cut(mask, 0);
		check_cut(mask, -EIO);
	}
	for (unsigned int mask = 0; mask < 16; mask++)
		for (unsigned int lag = 0; lag < 4; lag++)
			check_cycle(mask, lag);
	check_read_errors();
	check_faults();
	for (unsigned int mask = 0; mask < 16; mask++)
		check_calibration(mask);
	puts("Calibration: 16 polarities, lost acknowledgements, deadlines and feedback checked.");
	puts("Supply GPIO: 40 binding refusals, 64 cycles, 18 read faults and 6 late observations passed.");
	return 0;
}
#endif
