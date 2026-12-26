/* SPDX-License-Identifier: GPL-2.0-only */
/* Only the guest's rtl9607c_rxtx.o uses this compatibility include.
 * Linux 7.3 warns when the watchdog explicitly queues work on system_wq.
 * Use the per-CPU queue used by schedule_delayed_work() on that kernel.
 * Include the kernel declarations before providing the legacy name. */
#include <linux/version.h>
#include <linux/workqueue.h>

#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 3, 0)
#define system_wq system_percpu_wq
#endif
