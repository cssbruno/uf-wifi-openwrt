/* SPDX-License-Identifier: GPL-2.0-only */
/* The six status lights on the front, driven by the switch's own light
 * controller. The boot loader leaves them as they are, and so does this image
 * until the owner chooses something on the panel. Every write is masked. The
 * same registers hold the lights of the sockets and the functions of other
 * pins, among them those of the laser. */
#ifndef UF_RTL9607C_LIGHTS_H
#define UF_RTL9607C_LIGHTS_H

#define UF_LIGHTS_LINE	16U
/* Two bits per light: 0 is off, 1 on and 2 blinking. */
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

static const struct uf_light_state {
	const char *name;
	unsigned int low, high;
} uf_lights_states[] = {
	{ "off", 0, 0 }, { "waiting", 0x20000200, 0 }, { "online", 0x10000100, 0 },
};

/* One word and nothing else. */
static inline int uf_lights_parse(const char *line)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(uf_lights_states); i++) {
		size_t len = strlen(uf_lights_states[i].name);

		if (!strncmp(line, uf_lights_states[i].name, len) && !strcmp(line + len, "\n"))
			return i;
	}
	return -EINVAL;
}

/* 'update' changes the bits of the mask, like regmap_update_bits(). */
static inline int uf_lights_set(void *ctx, int (*update)(void *ctx, unsigned int reg, unsigned int mask, unsigned int value),
				bool ready, unsigned int state)
{
	unsigned int i;
	int err = 0;

	for (i = 0; !ready && !err && i < ARRAY_SIZE(uf_lights_setup); i++)
		err = update(ctx, uf_lights_setup[i].reg, uf_lights_setup[i].mask, uf_lights_setup[i].value);
	if (!err)
		err = update(ctx, UF_LIGHTS_LOW, UF_LIGHTS_LOW_MASK, uf_lights_states[state].low);
	if (!err)
		err = update(ctx, UF_LIGHTS_HIGH, UF_LIGHTS_HIGH_MASK, uf_lights_states[state].high);
	return err;
}
#endif
