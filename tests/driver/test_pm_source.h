/* SPDX-License-Identifier: GPL-2.0-only */
/* Return a prepared snapshot, independent of the requested route. */
struct pm_fixture {
	struct uf_pm_sample sample;
	unsigned int reads;
	int error;
};

static int read_meter(void *ctx, unsigned int entity, unsigned int id, struct uf_pm_sample *out)
{
	struct pm_fixture *f = ctx;

	(void)entity;
	(void)id;
	f->reads++;
	*out = f->sample;
	return f->error;
}

static struct uf_pm_source test_meter(struct pm_fixture *f)
{
	return (struct uf_pm_source){
		.ctx = f, .read = read_meter, .supported = UF_PM_ALL, .max_age_ns = 2000000000ULL,
	};
}
