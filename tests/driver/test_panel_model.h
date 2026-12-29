/* SPDX-License-Identifier: GPL-2.0-only */
/* The little of the kernel that the laser switch uses, for test_panel.c. */
#ifndef UF_TEST_PANEL_MODEL_H
#define UF_TEST_PANEL_MODEL_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#define __user
#define loff_t long long
#define CAP_SYS_ADMIN 21
#define GFP_KERNEL 0
#define THIS_MODULE NULL
#define UF_FIBER_PASSWORD 10
#define UF_DSA_FIRST_VID 4084

#define READ_ONCE(x) (x)
#define container_of(p, type, field) ((type *)((char *)(p) - offsetof(type, field)))
enum { NOTIFY_DONE = 0, SYS_RESTART, SYS_HALT, SYS_POWER_OFF };
struct notifier_block {
	int (*notifier_call)(struct notifier_block *, unsigned long, void *);
};
#include "session_trips.h"
enum { UF_S_IDLE, UF_S_WAIT, UF_S_ATTACHED, UF_S_RUN };
enum { UF_UP_CLOSED, UF_UP_CLAIMED, UF_UP_PINS, UF_UP_OPEN = 10 };
struct rtl960x_dsa;
struct regmap;
struct reset_control { int gets, puts; };
struct uf_ponip { struct reset_control *block, *clock; void *up; bool running; };
int uf_ponip_reserve(struct uf_ponip *, struct rtl960x_dsa *, struct regmap *);
int uf_ponip_release(struct uf_ponip *);
struct reset_control *reset_control_get_shared(struct rtl960x_dsa *, const char *);
void reset_control_put(struct reset_control *);
#define IS_ERR_OR_NULL(p) (!(p) || (uintptr_t)(p) >= (uintptr_t)-4095)
#define PTR_ERR_OR_ZERO(p) ((uintptr_t)(p) >= (uintptr_t)-4095 ? (int)(intptr_t)(p) : 0)
#define device rtl960x_dsa
struct dentry;
struct inode { void *i_private; };
struct seq_file { void *private; char text[256]; };
struct file { void *private_data; };
struct file_operations {
	void *owner, *llseek, *release, *read;
	int (*open)(struct inode *, struct file *);
	ssize_t (*write)(struct file *, const char *, size_t, loff_t *);
};
struct mutex { char unused; };
struct net_device { int index; };
struct dsa_port { struct net_device *conduit; };
struct dsa_switch { struct dsa_port *cpu; };
struct uf_controller { struct { int phase; } state; };
struct rtl960x_dsa { struct dsa_switch *ds; struct device *dev; struct uf_controller *gpon; struct regmap *map; };
struct uf_uplink { int stage; unsigned int lifted; struct { int phase, last; unsigned int attempts; enum uf_trip cause; } session; };
struct uf_fiber { struct uf_uplink line; };
struct uf_europa { int read; };
struct uf_fiber_board { struct device *dev; struct net_device *lower; void *lane, *channel; const struct uf_europa *reference; struct uf_ponip *packet; };
struct uf_fiber_service { unsigned int vid, priority; const unsigned char *password; };
int uf_fiber_open(struct uf_fiber *, struct uf_controller *, const struct uf_fiber_board *,
		  const struct uf_fiber_service *);
int uf_fiber_order(struct uf_fiber *, bool);
int uf_fiber_close(struct uf_fiber *);
int uf_ctl_profile(struct uf_europa *);

static struct {
	void *panel, *file;
	void (*remove)(void *);
	struct notifier_block *reboot;
	bool no_notifier;
	bool allowed, mutex, rtnl, freed, no_file;
	bool starting;	/* a start of the line holds RTNL, for seconds */
	bool ordering;	/* somebody else gives an order */
} sim;

static inline int register_reboot_notifier(struct notifier_block *nb)
{
	assert(!sim.reboot && !sim.file && nb->notifier_call);
	if (sim.no_notifier)
		return -ENOMEM;
	sim.reboot = nb;
	return 0;
}
static inline int unregister_reboot_notifier(struct notifier_block *nb)
{
	assert(sim.reboot == nb && !sim.mutex && !sim.rtnl);
	sim.reboot = NULL;
	return 0;
}

#define dsa_switch_for_each_cpu_port(port, ds) for ((port) = (ds)->cpu; (port); (port) = NULL)
#define dev_info(...) ((void)0)
#define dev_warn(...) ((void)0)
#define dev_err(...) ((void)0)
#define seq_read NULL
#define seq_lseek NULL
#define single_release NULL
#define lockdep_assert_held(m) ((void)(m), assert(sim.mutex))
#define mutex_init(m) ((void)(m))
#define mutex_lock(m) ((void)(m), assert(!sim.mutex && !sim.rtnl), sim.mutex = true)
#define mutex_unlock(m) ((void)(m), assert(sim.mutex), sim.mutex = false)
#define mutex_trylock(m) (!sim.ordering && (mutex_lock(m), true))
#define mutex_lock_interruptible(m) (mutex_lock(m), 0)

static inline void rtnl_lock(void) { assert(!sim.rtnl && !sim.starting); sim.rtnl = true; }
static inline bool rtnl_trylock(void)
{
	if (sim.starting)
		return false;
	rtnl_lock();
	return true;
}
static inline void rtnl_unlock(void) { assert(sim.rtnl); sim.rtnl = false; }
static inline bool capable(int cap) { return cap == CAP_SYS_ADMIN && sim.allowed; }
static inline int copy_from_user(void *to, const void *from, size_t n) { memcpy(to, from, n); return 0; }
static inline void *kzalloc(size_t n, int flags) { return calloc(1, n + flags); }
static inline void kfree(void *p) { sim.freed = p == sim.panel; free(p); }
static inline void kfree_sensitive(void *p) { free(p); }
static inline int single_open(struct file *f, int (*show)(struct seq_file *, void *), void *p)
{
	return f && show && p ? 0 : -EINVAL;
}
static inline void seq_printf(struct seq_file *s, const char *format, ...)
{
	va_list args;
	size_t used = strlen(s->text), room = sizeof(s->text) - used;
	int n;

	va_start(args, format);
	n = vsnprintf(s->text + used, room, format, args);
	va_end(args);
	assert(n >= 0 && (size_t)n < room);
}
static inline struct dentry *debugfs_create_file(const char *name, int mode, void *parent, void *p,
						 const struct file_operations *ops)
{
	assert(sim.reboot && !strcmp(name, "uf_fiber") && mode == 0600 && !parent && ops->write);
	sim.panel = p;
	if (sim.no_file)
		return (void *)(intptr_t)-ENOMEM;
	return sim.file = p;
}
static inline void debugfs_remove(struct dentry *entry) { assert(entry == sim.file); sim.file = NULL; }
static inline int devm_add_action_or_reset(struct device *dev, void (*remove)(void *), void *p)
{
	assert(dev && p == sim.panel);
	sim.remove = remove;
	return 0;
}
#endif
