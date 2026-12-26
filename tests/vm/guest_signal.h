/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless guest only. Observe values already sampled by the driver.
 * In particular, never reread an interrupt history register. */
enum guest_signal_event {
	SIG_LOSS, SIG_ACK, SIG_UP, SIG_DOWN, SIG_HELD, SIG_OFF, SIG_STOPPED,
	SIG_RETURN, SIG_O2, SIG_O3, SIG_O4, SIG_O5, SIG_SERVICE, SIG_COUNT
};

static struct {
	u64 ns[SIG_COUNT], sampled[SIG_COUNT], epoch, frame_ns;
	u32 value[SIG_COUNT], frame[SIG_COUNT], generation, delta_before, last_frame;
	unsigned int next;
	bool failed;
} guest_signal;

/* The IRQ thread, workqueue and event injector serialize through RTNL. */
static void guest_signal_step(enum guest_signal_event step, u32 value)
{
	unsigned int i = guest_signal.next;

	if (i != step || i >= SIG_COUNT) {
		guest_signal.failed = true;
		return;
	}
	guest_signal.ns[i] = ktime_get_ns();
	guest_signal.value[i] = value;
	if (i == SIG_UP || (i >= SIG_O2 && i <= SIG_O5)) {
		guest_signal.sampled[i] = guest_signal.frame_ns;
		guest_signal.frame[i] = guest_signal.last_frame;
	}
	smp_store_release(&guest_signal.next, i + 1);
}

static void guest_signal_irq(enum guest_signal_event step, u32 value)
{
	if (guest_signal.next >= SIG_ACK && guest_signal.next <= SIG_DOWN)
		guest_signal_step(step, value);
}

static int guest_signal_show(char *buf, const struct kernel_param *kp)
{
	static const char * const names[] = {
		"los", "ack", "up", "down", "hold", "off", "stopped",
		"return", "o2", "o3", "o4", "o5", "service"
	};
	unsigned int i;
	int n;

	BUILD_BUG_ON(ARRAY_SIZE(names) != SIG_COUNT);
	if (smp_load_acquire(&guest_signal.next) != SIG_COUNT || guest_signal.failed || !guest_signal.epoch ||
	    !guest_signal.generation || ctl->gtc.epoch != guest_signal.epoch + 1 ||
	    ctl->stream.generation != guest_signal.generation + 1 || !ctl->online)
		return -EPROTO;
	n = sysfs_emit(buf, "opttrace=v1 epoch=%llu generation=%u\n",
		       guest_signal.epoch, guest_signal.generation);
	for (i = 0; i < SIG_COUNT; i++)
		n += sysfs_emit_at(buf, n, "ot %s %llu %u %llu %u\n", names[i],
				   guest_signal.ns[i], guest_signal.value[i],
				   guest_signal.sampled[i], guest_signal.frame[i]);
	return n;
}

static const struct kernel_param_ops guest_signal_ops = { .get = guest_signal_show };
module_param_cb(signal_history, &guest_signal_ops, NULL, 0400);
