/* SPDX-License-Identifier: GPL-2.0-only */
/* The six status lights on the front, driven by the switch's own light
 * controller. The boot loader leaves them as they are, and so does this image
 * until the owner chooses something on the panel. Every write is masked. The
 * same registers hold the lights of the sockets and the functions of other
 * pins, among them those of the laser. */
#ifndef UF_RTL9607C_LIGHTS_H
#define UF_RTL9607C_LIGHTS_H

#define UF_LIGHTS	6U
#define UF_LIGHTS_LINE	(UF_LIGHTS + 2)
/* Two bits per light. Use only the steady levels, never the hardware flasher. */
#define UF_LIGHTS_TICK_MS 250U
#define UF_LIGHTS_LOW	0x1e054U
#define UF_LIGHTS_HIGH	0x1e058U
#define UF_LIGHTS_LOW_MASK	0x3c000fc0U
#define UF_LIGHTS_HIGH_MASK	0x0000000cU

struct uf_light_write {
	unsigned int reg, mask, value;
};

/* The lights are dark before their pins change hands. */
static const struct uf_light_write uf_lights_setup[] = {
	{ 0x1e000, 0x00000001, 0x00000000 },
	{ 0x1e010, 0x001f501e, 0x001b4000 }, { 0x1e014, 0x001f501e, 0x001b4000 },
	{ 0x1e018, 0x001f501e, 0x001b4000 }, { 0x1e038, 0x001f501e, 0x001b4000 },
	{ 0x1e03c, 0x001f501e, 0x001b4000 }, { 0x1e048, 0x001f501e, 0x001b4000 },
	{ UF_LIGHTS_LOW, UF_LIGHTS_LOW_MASK, 0 }, { UF_LIGHTS_HIGH, UF_LIGHTS_HIGH_MASK, 0 },
	{ 0x1e068, 0x0204c070, 0x0004c070 },
	{ 0x23010, 0x00826038, 0x00026038 },
	/* From here on the pins 9, 10, 12, 20, 21 and 35 belong to the controller. */
	{ 0x00038, 0x00301600, 0 }, { 0x0003c, 0x00000008, 0 },
};

/* Where the two bits of each light are, in the order of the controller. */
static const struct {
	unsigned int reg, shift;
} uf_lights_place[UF_LIGHTS] = {
	{ UF_LIGHTS_LOW, 6 }, { UF_LIGHTS_LOW, 8 }, { UF_LIGHTS_LOW, 10 },
	{ UF_LIGHTS_LOW, 26 }, { UF_LIGHTS_LOW, 28 }, { UF_LIGHTS_HIGH, 2 },
};

/* One digit per light and nothing else. */
static inline int uf_lights_parse(const char *line)
{
	unsigned int i;

	for (i = 0; i < UF_LIGHTS; i++)
		if (line[i] < '0' || line[i] > '3')
			return -EINVAL;
	return strcmp(line + i, "\n") ? -EINVAL : 0;
}

/* A full slow cycle takes eight ticks. Return the number of ticks to the
 * next edge, or zero to stop the timer. All lights start in phase. */
static inline unsigned int uf_lights_frame(const char *state, unsigned int tick, char *frame)
{
	unsigned int i, step = 0;

	for (i = 0; i < UF_LIGHTS; i++) {
		if (state[i] == '3') {
			frame[i] = tick & 1 ? '0' : '1';
			step = 1;
		} else if (state[i] == '2') {
			frame[i] = tick & 4 ? '0' : '1';
			if (!step)
				step = 4;
		} else {
			frame[i] = state[i];
		}
	}
	frame[i] = '\n';
	frame[i + 1] = '\0';
	return step;
}

/* 'update' changes the bits of the mask, like regmap_update_bits(). */
static inline int uf_lights_set(void *ctx, int (*update)(void *ctx, unsigned int reg, unsigned int mask, unsigned int value),
				bool ready, const char *state)
{
	unsigned int i, low = 0, high = 0;
	int err = 0;

	for (i = 0; i < UF_LIGHTS; i++)
		if (state[i] != '0' && state[i] != '1')
			return -EINVAL;
	for (i = 0; !ready && !err && i < ARRAY_SIZE(uf_lights_setup); i++)
		err = update(ctx, uf_lights_setup[i].reg, uf_lights_setup[i].mask, uf_lights_setup[i].value);
	for (i = 0; i < UF_LIGHTS; i++) {
		unsigned int bits = (unsigned int)(state[i] - '0') << uf_lights_place[i].shift;

		if (uf_lights_place[i].reg == UF_LIGHTS_LOW)
			low |= bits;
		else
			high |= bits;
	}
	if (!err)
		err = update(ctx, UF_LIGHTS_LOW, UF_LIGHTS_LOW_MASK, low);
	if (!err)
		err = update(ctx, UF_LIGHTS_HIGH, UF_LIGHTS_HIGH_MASK, high);
	return err;
}
#endif
