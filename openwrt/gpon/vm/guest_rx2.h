/* SPDX-License-Identifier: GPL-2.0-only */
/* Synthetic platform resource and two IRQs in one simulated domain.
 * There is no physical bus, NIC, register mapping or device tree node. */
static struct platform_device *rx2_dev;
static struct uf_gmac_irq_owner guest_irq_owner;
static struct uf_gmac_irq_ref previous_irq;
static unsigned int guest_irq_requests, guest_irq_foreign, guest_irq_stale;
static struct {
	struct uf_gmac_irq_ref prior;
	struct uf_rx_feedback feedback;
	unsigned int attached, retained, released, stops, reopened, fences;
	int error;
} stop_lab;
enum guest_rx2_boundary { RX2_BIND, RX2_ATTACH, RX2_RELEASE };
static int guest_rx2_residue(enum guest_rx2_boundary stage, const struct uf_scheduler *ops);

const struct uf_gmac_irq_owner *rtl9607c_gmac_irq_owner(struct net_device *dev)
{
	return dev == gmac ? &guest_irq_owner : NULL;
}

static struct {
	bool requested;
	unsigned int cold, replaced, reused, data_stale;
	unsigned int rejected, retained, refused_open, conflicts;
	unsigned int invalid, foreign, released;
	bool direct, scheduler;
	unsigned int blocked, attached;
	unsigned int retired, preserved, unsafe;
} rx2_lab;

static const struct uf_rx2_format guest_format = {
	.count = UF_OMCC_DEPTH, .stride = 2048, .shift = 2, .extended = true,
};

static struct uf_rx2_service guest_management = {
	.sid = 64, .tcont_slot = 0, .rx_reason = UF_9607C_OMCI_REASON,
	.completion_timeout_ms = 300000, .rx_timeout_ms = 300000,
	.tx = { .set = guest_tx_admit, .sense = guest_tx_sense },
};

static int guest_alternate_admit(struct uf_controller *c, bool enable)
{
	return -EPROTO;
}

/* An existing RX2 binding cannot adopt a different upstream controller
 * or start while a previous TX reservation is still in flight. */
static int guest_tx_preflight(void)
{
	struct uf_omcc_ops sentinel, out;
	unsigned int i, commands = tx_lab.commands;

	memset(&sentinel, 0xa5, sizeof(sentinel));
	for (i = 0; i < 12; i++) {
		struct uf_rx2_service service = guest_management;
		int rc, expected = -EBUSY;

		memcpy(&out, &sentinel, sizeof(out));
		switch (i) {
		case 0: service.tx.sense = NULL; expected = -EINVAL; break;
		case 1: service.tx.set = guest_alternate_admit; expected = -ESTALE; break;
		case 2: guest_rx2.tx_lock = NULL; expected = -ESTALE; break;
		case 3: guest_rx2.tx_ring = NULL; expected = -ESTALE; break;
		case 4: guest_tx.pending = 1; break;
		case 5: guest_tx.omcc.owner = ctl; break;
		case 6: tx_lab.admitted = true; break;
		case 7: tx_lab.busy = true; break;
		case 8: tx_lab.fail_read = true; expected = -ENXIO; break;
		case 9: tx_lab.missing = true; expected = -EIO; break;
		case 10: guest_rx2.tx.open = true; break;
		case 11: guest_rx2.tx.closing = true; break;
		}
		rc = uf_rx2_management(&guest_rx2, ctl, &service, &out);
		guest_rx2.tx_lock = guest_port.lock;
		guest_rx2.tx_ring = guest_port.ring;
		guest_tx.pending = 0;
		guest_tx.omcc.owner = NULL;
		tx_lab.admitted = tx_lab.busy = false;
		guest_rx2.tx.open = guest_rx2.tx.closing = false;
		if (rc != expected || tx_lab.commands != commands || tx_lab.fail_read ||
		    tx_lab.missing || memcmp(&out, &sentinel, sizeof(out)) ||
		    guest_rx2.tx.control.set != guest_tx_admit || !uf_rx2_bound(&guest_rx2, ctl))
			return -EPROTO;
		tx_lab.refused++;
	}
	return 0;
}

/* The address of a different controller is not a claim, even if all
 * visible attachment fields point at this device. Exercise the same
 * operations again between a successful release and the next bind. */
static int guest_rx2_stale(struct uf_controller *c, unsigned int *refused)
{
	const struct uf_omcc_ops *ops = &guest_rx2_ops;
	struct uf_rx_layout layout = { .base = 77 };
	struct uf_rx_state state = { .idle = 91 };
	unsigned long flags;
	bool denied;

	spin_lock_irqsave(&guest_poller.lock, flags);
	denied = ops->rx_pending(c) == -ESTALE && ops->rx_mask(c, true) == -ESTALE &&
		 ops->rx_mask(c, false) == -ESTALE && ops->rx_ack(c) == -ESTALE &&
		 ops->rx_state(c, &state) == -ESTALE && state.idle == 91;
	spin_unlock_irqrestore(&guest_poller.lock, flags);
	if (!denied || ops->rx_publish(c, &layout) != -ESTALE ||
	    ops->rx_readback(c, &layout) != -ESTALE || layout.base != 77 ||
	    ops->rx_fenced(c) != -ESTALE)
		return -EPROTO;
	*refused += 8;
	return 0;
}

static int guest_rx2_setup(void)
{
	struct uf_omcc_ops sentinel, out;
	struct uf_rx2 copy = guest_rx2;
	unsigned int i, reads = irq_lab.samples;
	int rc;

	ASSERT_RTNL();
	copy.self = &copy;
	memset(&sentinel, 0xa5, sizeof(sentinel));
	for (i = 0; i < 20; i++) {
		struct uf_rx2_service service = guest_management;
		struct uf_rx2 *b = &guest_rx2;

		memcpy(&out, &sentinel, sizeof(out));
		switch (i) {
		case 5: service.tx.set = NULL; break;
		case 6: service.rx_reason = 202; break;
		case 7: service.sid = UF_MAX_SID + 1; break;
		case 8: service.tcont_slot = 32; break;
		case 9: service.completion_timeout_ms = 0; break;
		case 10: service.rx_timeout_ms = 0; break;
		case 11: b = &copy; break;
		case 12: guest_gate.uncertain = true; break;
		case 13: guest_rx2.storage.layout.shift++; break;
		case 14: guest_poller.owner = ctl; break;
		case 15: guest_poller.armed = true; break;
		case 16: guest_poller.enabled = true; break;
		case 17: guest_rx->epoch = 1; break;
		case 18: guest_rx->owner = ctl; break;
		case 19: ctl->net.conduit = gmac; break;
		}
		rc = uf_rx2_management(i == 1 ? NULL : b, i == 2 ? NULL : ctl,
				       i ? &service : NULL,
				       i == 3 ? NULL : i == 4 ? &ctl->omcc.ops : &out);
		guest_gate.uncertain = false;
		guest_rx2.storage = copy.storage;
		guest_poller.owner = guest_rx->owner = NULL;
		guest_poller.armed = guest_poller.enabled = false;
		guest_rx->epoch = 0;
		ctl->net.conduit = NULL;
		if (rc != (i <= 10 ? -EINVAL : i <= 13 ? -ESTALE : -EBUSY) ||
		    memcmp(&out, &sentinel, sizeof(out)) || ctl->omcc.ops.tx_dev) {
			pr_err("Guest RX2 profile %u returned %d\n", i, rc);
			return -EPROTO;
		}
		rx2_lab.invalid++;
	}
	rc = uf_rx2_management(&guest_rx2, ctl, &guest_management, &guest_rx2_ops);
	if (rc || guest_rx2_ops.tx_dev != gmac || !guest_rx2_ops.gate ||
	    guest_rx2_ops.rx_count != UF_OMCC_DEPTH || guest_rx2_ops.rx_stride != 2048 ||
	    guest_rx2_ops.rx_shift != 2 || guest_rx2_ops.sid != 64 || guest_rx2_ops.tcont_slot ||
	    guest_rx2_ops.rx_reason != UF_9607C_OMCI_REASON || irq_lab.samples != reads ||
	    !guest_rx2_ops.rx_pending || !guest_rx2_ops.rx_mask || !guest_rx2_ops.rx_ack ||
	    !guest_rx2_ops.rx_state || !guest_rx2_ops.rx_publish ||
	    !guest_rx2_ops.rx_readback || !guest_rx2_ops.rx_fenced)
		return -EPROTO;
	return 0;
}

static void guest_rx2_destroy(void *ctx)
{
	platform_device_unregister(ctx);
	irq_dispose_mapping(rx_hw.irq);
}

static int guest_rx2_init(void)
{
	struct resource irq;
	int rc;

	irq_domain = devm_irq_domain_create_sim(root, NULL, 2);
	if (IS_ERR(irq_domain))
		return PTR_ERR(irq_domain);
	rx_hw.irq = irq_create_mapping(irq_domain, 1);
	if (!rx_hw.irq)
		return -ENODEV;
	irq = (struct resource)DEFINE_RES_IRQ(rx_hw.irq);
	rx2_dev = platform_device_register_simple("uf-synthetic-gmac", PLATFORM_DEVID_NONE, &irq, 1);
	if (IS_ERR(rx2_dev)) {
		irq_dispose_mapping(rx_hw.irq);
		return PTR_ERR(rx2_dev);
	}
	rc = devm_add_action_or_reset(root, guest_rx2_destroy, rx2_dev);
	if (!rc)
		rc = guest_source_init(&rx2_dev->dev);
	return rc ?: guest_dma_init(&rx2_dev->dev);
}

static int guest_rx2_request(void)
{
	int rc = request_irq(rx_hw.irq, guest_gmac_irq, 0, "uf-guest-gmac", &guest_port);

	if (!rc) {
		uf_gmac_irq_opened(&guest_irq_owner, &guest_port, rx_hw.irq);
		guest_irq_requests++;
	}
	rx2_lab.requested = !rc;
	return rc;
}

static int guest_rx2_free(void)
{
	int rc;

	if (!rx2_lab.requested)
		return -ENODEV;
	rc = uf_gmac_irq_stopping(&guest_irq_owner, &guest_port, rx_hw.irq);
	free_irq(rx_hw.irq, &guest_port);
	rx2_lab.requested = false;
	if (rc || guest_rx2.owner || guest_source.map || guest_rx2.data ||
	    irq_has_action(rx_hw.irq) || !rtl9607c_gmac_rx_owned(gmac))
		return rc ?: -EPROTO;
	stop_lab.released++;
	return 0;
}

static irqreturn_t guest_foreign_irq(int irq, void *data)
{
	return IRQ_NONE;
}

/* Same Linux IRQ and irq_data, first with no action, then with another
 * driver's handler, finally with a fresh registration by this GMAC. */
static int guest_rx2_renew(struct irq_data *data)
{
	unsigned int reads = irq_lab.samples;
	int rc;

	if (irq_has_action(rx_hw.irq) || uf_gmac_irq_live(&previous_irq, &guest_port, rx_hw.irq) ||
	    !uf_gmac_irq_original(&previous_irq, &guest_port))
		return -EPROTO;
	rc = request_irq(rx_hw.irq, guest_foreign_irq, 0, "uf-guest-other", &guest_irq_foreign);
	if (rc)
		return rc;
	rc = uf_rx2_bind(&guest_rx2, ctl, gmac, &guest_gate, &guest_route);
	free_irq(rx_hw.irq, &guest_irq_foreign);
	if (rc != -ENODEV || guest_rx2.owner || guest_source.map || irq_lab.samples != reads)
		return -EPROTO;
	guest_irq_foreign++;
	rc = guest_rx2_request();
	if (rc)
		return rc;
	if (irq_get_irq_data(rx_hw.irq) != data || !irq_has_action(rx_hw.irq) ||
	    uf_gmac_irq_original(&previous_irq, &guest_port))
		return -EPROTO;
	return 0;
}

/* A second controller has its own source and gate. It must not acquire
 * the same GMAC even after a failed release by the original controller. */
static int guest_rx2_conflict(void)
{
	struct uf_rx_source source = {};
	struct uf_ring2 ring = guest_ring;
	struct uf_rx_gate gate = guest_gate;
	struct uf_rx2 claim = {};
	struct uf_controller *other;
	unsigned int reads = irq_lab.samples;
	int rc;

	ring.source = &source;
	gate.ring = &ring;
	other = kvzalloc(sizeof(*other), GFP_KERNEL);
	if (!other)
		return -ENOMEM;
	other->switch_irq = line.irq;
	rc = uf_rx2_bind(&claim, other, gmac, &gate, &guest_route);
	if (!rc)
		uf_rx2_unbind(&claim, other);
	other->net.conduit = gmac;
	other->omcc.poller = &guest_poller;
	other->omcc.rx = guest_rx;
	other->omcc.ops = guest_rx2_ops;
	if (guest_rx2_stale(other, &rx2_lab.foreign))
		rc = -EPROTO;
	kvfree(other);
	if (rc != -EBUSY || source.map || claim.owner || irq_lab.samples != reads ||
	    !uf_rx2_bound(&guest_rx2, ctl))
		return -EPROTO;
	/* A byte-for-byte copy cannot drop another instance's claim. */
	claim = guest_rx2;
	if (uf_rx2_unbind(&claim, ctl) != -ESTALE || !uf_rx2_bound(&guest_rx2, ctl))
		return -EPROTO;
	rx2_lab.conflicts++;
	return 0;
}

/* Two passes over engine and format at bind. At release these same
 * passes surround the two engine samples across synchronize_irq(). */
static int guest_rx2_drift(bool release)
{
	u8 *original = guest_rx->data;
	unsigned int i;
	int rc;

	ASSERT_RTNL();
	for (i = 1; i <= (release ? 10 : 4); i++) {
		storage_lab.at = i;
		storage_lab.calls = 0;
		rc = release ? uf_rx2_unbind(&guest_rx2, ctl) :
			       uf_rx2_bind(&guest_rx2, ctl, gmac, &guest_gate, &guest_route);
		storage_lab.at = 0;
		if (guest_rx->data != original + 1)
			return -EPROTO;
		guest_rx->data = original;
		if (rc != -ESTALE || gate_lab.opens || ring_lab.writes || rx_hw.acks ||
		    irq_lab.enabled || irq_lab.disabled || !rx_hw.masked || rx_hw.status)
			return -EPROTO;
		if (release) {
			if (!uf_rx2_bound(&guest_rx2, ctl) || !guest_source.map)
				return -EPROTO;
			storage_lab.retained++;
		} else {
			if (guest_rx2.owner || guest_source.map)
				return -EPROTO;
			storage_lab.refused++;
		}
	}
	return 0;
}

static int guest_rx2_acquire(const struct uf_rx2_format *format)
{
	return uf_rx2_acquire(&guest_rx2, ctl, gmac, &guest_gate, &guest_route, format);
}

/* Exercise cold allocation after IRQ registration. The last failure is
 * the very first shared-ring read after allocating coherent memory. */
static int guest_rx2_allocate(void)
{
	unsigned int i;

	for (i = 0; i < 8; i++) {
		struct uf_rx2_format format = guest_format;
		int rc, expected = -EINVAL;

		switch (i) {
		case 0: break; /* missing profile */
		case 1: format.count--; break;
		case 2: format.stride++; break;
		case 3: format.shift = U32_MAX; break;
		case 4: format.stride = 64; expected = -EMSGSIZE; break;
		case 5: guest_port.extended = false; expected = -EOPNOTSUPP; break;
		case 6: rx_hw.status = GUEST_MGMT; expected = -EBUSY; break;
		case 7:
			shared.mode = 1;
			shared.fault_at = shared.reads + 17;
			expected = -EIO;
			break;
		}
		rc = guest_rx2_acquire(i ? &format : NULL);
		guest_port.extended = true;
		shared.fault_at = shared.mode = 0;
		if (rc != expected || guest_rx2.owner || guest_source.map ||
		    gate_lab.opens || ring_lab.writes || rx_hw.acks || !rx_hw.masked ||
		    rx_hw.status != (i == 6 ? GUEST_MGMT : 0) ||
		    !!guest_port.rx != (i == 7) || !!guest_allocation.self != (i == 7)) {
			pr_err("Guest RX2 allocation case %u returned %d, expected %d\n", i, rc, expected);
			return -EPROTO;
		}
		rx_hw.status = 0;
		rx2_lab.cold++;
	}
	guest_rx = guest_port.rx;
	if (!rtl9607c_gmac_rx_owned(gmac) || guest_rx_checks() || !guest_rx_idle())
		return -EPROTO;
	return 0;
}

/* No bind-time snapshot can detect these replacements on its own.
 * Check the allocation between claims, before any scan of its bytes. */
static int guest_rx2_replaced(void)
{
	struct uf_gmac_omcc_rx original = *guest_rx;
	unsigned int i;

	for (i = 0; i < 9; i++) {
		struct uf_gmac_omcc_rx copy = original;
		unsigned int reads = shared.reads;
		int rc;

		switch (i) {
		case 0: guest_port.rx = NULL; break;
		case 1: guest_port.rx = &copy; break;
		case 2: guest_rx->desc++; break;
		case 3: guest_rx->data++; break;
		case 4: guest_rx->base ^= 4; break;
		case 5: guest_rx->buffers ^= 4; break;
		case 6: guest_rx->count *= 2; break;
		case 7: guest_rx->stride -= 4; break;
		case 8: guest_rx->shift++; break;
		}
		rc = uf_rx2_bind(&guest_rx2, ctl, gmac, &guest_gate, &guest_route);
		if (rc != -ESTALE || shared.reads != reads || guest_rx2.owner || guest_source.map ||
		    rtl9607c_gmac_rx_owned(gmac) ||
		    PTR_ERR_OR_ZERO(rtl9607c_gmac_prepare_rx(gmac, 8, 2048, 2, true)) != -ESTALE ||
		    guest_port.rx != (!i ? NULL : i == 1 ? &copy : guest_rx))
			return -EPROTO;
		guest_port.rx = guest_rx;
		*guest_rx = original;
		if (!rtl9607c_gmac_rx_owned(gmac) || !guest_rx_idle())
			return -EPROTO;
		rx2_lab.replaced++;
	}
	return 0;
}

static int guest_rx2_reuse(void)
{
	int rc = guest_rx2_acquire(&guest_format);

	if (rc)
		return rc;
	if (guest_port.rx != guest_rx || guest_rx2.storage.ring != guest_rx ||
	    guest_rx2.storage.data != guest_allocation.data ||
	    guest_rx2.storage.desc != guest_allocation.desc || !uf_rx2_bound(&guest_rx2, ctl))
		return -EPROTO;
	rx2_lab.reused++;
	return 0;
}

/* Exercise every status/format observation before bind and on both
 * sides of synchronize_irq at release. Keep the successful binding for
 * all subsequent traffic and fault injection. */
static int guest_feedback_setup(void)
{
	unsigned int release, kind, at;
	int rc;

	feedback_ring = guest_ring;
	feedback_ring.engine = NULL;
	feedback_ring.shape = NULL;
	feedback_ring.feedback = &guest_feedback;
	guest_gate.ring = &feedback_ring;
	for (release = 0; release < 2; release++) {
		if (release) {
			rc = guest_rx2_reuse();
			if (rc || guest_gate.ring != &guest_rx2.reserved_ring ||
			    guest_gate.ring->feedback != &guest_rx2.feedback)
				return -EPROTO;
			/* A subsequent edit to both input objects must have no effect. */
			guest_feedback.status_reg = UF_GATE_IO1;
			feedback_ring.feedback = NULL;
		}
		for (kind = 0; kind < 2; kind++) {
			for (at = 1; at <= (release ? 10 : 4); at++) {
				feedback_lab.step = 0;
				feedback_lab.failed_at = at;
				feedback_lab.invalid = kind;
				rc = release ? uf_rx2_unbind(&guest_rx2, ctl) :
					       guest_rx2_acquire(&guest_format);
				feedback_lab.failed_at = 0;
				if (rc != (kind ? -EIO : -ENXIO) || feedback_lab.step != at ||
				    ring_lab.writes || gate_lab.opens || rx_hw.acks || !rx_hw.masked ||
				    !guest_rx_idle() || !rtl9607c_gmac_rx_owned(gmac) ||
				    (release ? !uf_rx2_bound(&guest_rx2, ctl) || !guest_source.map :
				     guest_rx2.owner || guest_source.map || guest_gate.ring != &feedback_ring)) {
					pr_err("Guest feedback release=%u kind=%u at=%u rc=%d step=%u\n",
					       release, kind, at, rc, feedback_lab.step);
					return -EPROTO;
				}
				if (release)
					feedback_lab.retained++;
				else
					feedback_lab.refused++;
			}
		}
	}
	return 0;
}

static int guest_feedback_summary(char *buf, const struct kernel_param *kp)
{
	if (feedback_lab.failed_at || feedback_lab.refused != 8 || feedback_lab.retained != 20 ||
	    !feedback_lab.open || !feedback_lab.busy || !feedback_lab.format ||
	    guest_gate.ring != &feedback_ring || stop_lab.stops != 1 || stop_lab.error ||
	    stop_lab.feedback.status_reg != 0x1100 || guest_feedback.status_reg != UF_GATE_IO1 ||
	    feedback_ring.feedback)
		return -EPROTO;
	return sysfs_emit(buf, "rxfeedback=v1 refused=%u retained=%u status=%u format=%u open=%u busy=%u\n",
			  feedback_lab.refused, feedback_lab.retained, feedback_lab.status,
			  feedback_lab.format, feedback_lab.open, feedback_lab.busy);
}

static const struct kernel_param_ops guest_feedback_ops = { .get = guest_feedback_summary };
module_param_cb(rx_feedback, &guest_feedback_ops, NULL, 0400);

/* The reading is intentionally from the GMAC, never the switch word
 * used to request admission. This layout is local to the fixture. */
static const struct uf_tx_feedback guest_tx_feedback = {
	.policy = UF_TX_FEEDBACK_TAGGED, .status_reg = 0x1108, .status_valid = BIT(16),
	.admitted = BIT(3), .idle = BIT(0), .inverted = BIT(3), .sid_mask = GENMASK(30, 24),
};

static int guest_tx_feedback_setup(void)
{
	static const int errors[] = { -ENXIO, -EIO, -ESTALE, -EBUSY, -EBUSY, -EIO };
	struct uf_rx2_service service = guest_management;
	struct uf_tx_feedback profile = guest_tx_feedback;
	struct uf_omcc_ops out, sentinel;
	unsigned int at, i, commands = tx_lab.commands;
	int rc;

	/* Use a board command with a GMAC reader before exercising the
	 * separate SID command path with the same observation source. */
	rc = uf_rx2_bind(&guest_rx2, ctl, gmac, &guest_gate, &guest_route);
	if (rc)
		return rc;
	service.tx.sense = NULL;
	service.tx_feedback = &profile;
	memset(&sentinel, 0xa5, sizeof(sentinel));
	for (i = 0; i < ARRAY_SIZE(errors); i++) {
		tx_status.at = 1;
		tx_status.reads = 0;
		tx_status.fault = i + 1;
		memcpy(&out, &sentinel, sizeof(out));
		rc = uf_rx2_management(&guest_rx2, ctl, &service, &out);
		tx_status.at = 0;
		if (rc != errors[i] || tx_status.reads != 1 || tx_lab.commands != commands ||
		    guest_rx2.tx.control.set || guest_rx2.tx_feedback.policy ||
		    memcmp(&out, &sentinel, sizeof(out)))
			return -EPROTO;
		tx_status.refused++;
	}
	if (uf_rx2_management(&guest_rx2, ctl, &service, &out) ||
	    guest_rx2.tx.control.set != guest_tx_admit || guest_rx2.feedback_sid != 64)
		return -EPROTO;
	for (i = 0; i < 10; i++) {
		struct uf_rx2_service request = service;
		unsigned int samples = tx_status.samples;

		profile = guest_tx_feedback;
		switch (i) {
		case 0: profile.status_reg += 4; break;
		case 1: profile.status_valid = BIT(17); break;
		case 2: profile.admitted = BIT(2); break;
		case 3: profile.idle = BIT(1); break;
		case 4: profile.inverted = 0; break;
		case 5: profile.sid_mask >>= 1; break;
		case 6: profile.policy = UF_TX_FEEDBACK_UNKNOWN; break;
		case 7: request.sid++; break;
		case 8: request.tx_feedback = NULL; request.tx.sense = guest_tx_sense; break;
		case 9: request.tx.sense = guest_tx_sense; break;
		}
		memcpy(&out, &sentinel, sizeof(out));
		rc = uf_rx2_management(&guest_rx2, ctl, &request, &out);
		if (rc != (i == 9 ? -EINVAL : -ESTALE) || tx_status.samples != samples ||
		    memcmp(&out, &sentinel, sizeof(out)) || tx_lab.commands != commands)
			return -EPROTO;
		tx_status.stale++;
	}
	profile.status_reg = UF_GATE_IO1;
	for (at = 1; at <= 2; at++) {
		for (i = 0; i < ARRAY_SIZE(errors); i++) {
			tx_status.at = at;
			tx_status.reads = 0;
			tx_status.fault = i + 1;
			rc = uf_rx2_unbind(&guest_rx2, ctl);
			tx_status.at = 0;
			if (rc != errors[i] || tx_status.reads != at || tx_lab.commands != commands ||
			    !uf_rx2_bound(&guest_rx2, ctl) || !guest_rx_idle() ||
			    !uf_tx_feedback_same(&guest_rx2.tx_feedback, &guest_tx_feedback))
				return -EPROTO;
			tx_status.retained++;
		}
	}
	tx_status.fault = 0;
	return uf_rx2_unbind(&guest_rx2, ctl);
}

static int guest_tx_live_checks(struct uf_controller *c)
{
	static const int failures[] = { 1, 2, 3, 6 };
	static const int errors[] = { -ENXIO, -EIO, -ESTALE, -EIO };
	unsigned int i, reads = guest_rx2.readbacks, commands = tx_lab.commands;

	if (!tx_lab.admitted || !guest_rx2.tx.open)
		return -EPROTO;
	for (i = 0; i < ARRAY_SIZE(failures); i++) {
		struct uf_rx_layout out = { .base = 77, .count = 99, .stride = 55, .shift = 22 };
		int rc;

		tx_status.at = 1;
		tx_status.reads = 0;
		tx_status.fault = failures[i];
		rc = guest_rx2_ops.rx_readback(c, &out);
		tx_status.at = tx_status.fault = 0;
		if (rc != errors[i] || tx_status.reads != 1 || guest_rx2.readbacks != reads ||
		    tx_lab.commands != commands || out.base != 77 || out.count != 99 ||
		    out.stride != 55 || out.shift != 22)
			return -EPROTO;
		tx_status.live++;
	}
	return 0;
}

static int guest_tx_feedback_summary(char *buf, const struct kernel_param *kp)
{
	if (tx_status.at || tx_status.fault || tx_status.refused != 6 || tx_status.retained != 12 ||
	    tx_status.stale != 10 || tx_status.live != 4 || tx_status.aliases != 2 ||
	    !tx_status.active || !tx_status.busy || tx_status.samples < closed_readbacks ||
	    stop_lab.stops != 1 || stop_lab.error)
		return -EPROTO;
	return sysfs_emit(buf, "txfeedback=v1 refused=%u stale=%u aliases=%u retained=%u live=%u "
			  "samples=%u active=%u busy=%u\n",
			  tx_status.refused, tx_status.stale, tx_status.aliases, tx_status.retained,
			  tx_status.live, tx_status.samples, tx_status.active, tx_status.busy);
}

static const struct kernel_param_ops guest_tx_feedback_ops = { .get = guest_tx_feedback_summary };
module_param_cb(tx_feedback, &guest_tx_feedback_ops, NULL, 0400);

static int guest_sid_setup(void)
{
	static struct uf_omcc_sid sid = {
		.policy = UF_OMCC_SID_EXCLUSIVE, .sid = 64, .tcont_slot = 0, .local_us = 7,
	};
	struct uf_omcc_ops out, sentinel;
	unsigned int i;
	int rc;

	sid.map = table_map;
	guest_management.tx.set = NULL;
	guest_management.tx.sense = NULL;
	guest_management.tx_feedback = &guest_tx_feedback;
	guest_management.upstream = &sid;
	memset(&sentinel, 0xa5, sizeof(sentinel));
	for (i = 0; i < 2; i++) {
		struct uf_rx2_service request = guest_management;
		struct uf_tx_feedback bad = guest_tx_feedback;

		bad.status_reg = i ? 0x1100 : 0x1104;
		request.tx_feedback = &bad;
		memcpy(&out, &sentinel, sizeof(out));
		if (uf_rx2_management(&guest_rx2, ctl, &request, &out) != -EINVAL ||
		    guest_rx2.tx.control.set || memcmp(&out, &sentinel, sizeof(out)))
			return -EPROTO;
		tx_status.aliases++;
	}
	for (i = 0; i < 11; i++) {
		struct uf_rx2_service request = guest_management;
		struct uf_omcc_sid changed = sid;
		int expected = i < 7 ? -EINVAL : -ESTALE;

		if (i == 8 && uf_rx2_management(&guest_rx2, ctl, &guest_management, &out))
			return -EPROTO;
		request.upstream = &changed;
		switch (i) {
		case 0: changed.policy = UF_OMCC_SID_UNVERIFIED; break;
		case 1: changed.map = guest_rx2.map; break;
		case 2: changed.sid++; break;
		case 3: changed.tcont_slot++; break;
		case 4: changed.local_us = 32; break;
		case 5: request.tx.set = guest_tx_admit; break;
		case 6: request.tx_feedback = NULL; break;
		case 7: sid_bus.enabled = true; break;
		case 8: changed.local_us++; break;
		case 9: changed.sid = ++request.sid; break;
		case 10: request.upstream = NULL; request.tx.set = guest_tx_admit; break;
		}
		memcpy(&out, &sentinel, sizeof(out));
		rc = uf_rx2_management(&guest_rx2, ctl, &request, &out);
		sid_bus.enabled = false;
		if (rc != expected || sid_bus.opens || sid_bus.closes || memcmp(&out, &sentinel, sizeof(out)))
			return -EPROTO;
		sid_bus.refused++;
	}
	return 0;
}

static int guest_rx2_start(void)
{
	struct irq_data *first;
	unsigned int i;
	int rc;

	ASSERT_RTNL();
	/* The mapped but unrequested GMAC IRQ must not qualify. */
	if (guest_rx2_acquire(&guest_format) != -ENODEV || guest_port.rx ||
	    guest_rx2.owner || guest_source.map || guest_allocation.self)
		return -EPROTO;
	rx2_lab.rejected++;
	rc = guest_rx2_request();
	if (rc)
		return rc;
	if (guest_rx2_allocate() || guest_rx2_replaced())
		return -EPROTO;
	for (i = 0; i < 19; i++) {
		struct uf_rx_irq_route route = guest_route;
		struct uf_ring2 ring = guest_ring;
		struct uf_rx_gate gate = guest_gate;
		struct net_device *lower = gmac;

		gate.ring = &ring;
		switch (i) {
		case 0: ctl->switch_irq = rx_hw.irq; break;
		case 1: lower = wan; break;
		case 2: ring.port = NULL; break;
		case 3: ring.engine = NULL; break;
		case 4: ring.shape = NULL; break;
		case 5: ring.cpu_mask = 1; break;
		case 6: ring.offset_mask |= ring.size_mask; break;
		case 7: gate.priorities ^= BIT(3); break;
		case 8: route.enable = BIT(2); break;
		case 9: route.pending = GUEST_LAN; break;
		case 10: rx_hw.masked = false; break;
		case 11: rx_hw.status = GUEST_MGMT | GUEST_LAN; break;
		case 12: gate_lab.changed = true; break;
		case 13: line.dma_busy = true; break;
		case 14: guest_poller.armed = true; break;
		case 15: ring_lab.stride ^= 4; break;
		case 16: ring_lab.shift++; break;
		case 17: ring.threshold ^= 1; break;
		case 18: guest_port.rx = NULL; break;
		}
		rc = uf_rx2_bind(&guest_rx2, ctl, lower, &gate, &route);
		ctl->switch_irq = line.irq;
		guest_poller.armed = line.dma_busy = gate_lab.changed = false;
		guest_port.rx = guest_rx;
		ring_lab.stride = 2048;
		ring_lab.shift = 2;
		if (rc >= 0 || guest_rx2.owner || guest_source.map || gate_lab.opens ||
		    ring_lab.writes || rx_hw.acks || irq_lab.enabled || irq_lab.disabled ||
		    rx_hw.masked != (i != 10) ||
		    rx_hw.status != (i == 11 ? (GUEST_MGMT | GUEST_LAN) : 0))
			return -EPROTO;
		rx_hw.masked = true;
		rx_hw.status = 0;
		rx2_lab.rejected++;
	}
	rc = guest_rx2_drift(false);
	if (rc)
		return rc;
	rc = guest_rx2_residue(RX2_BIND, NULL);
	if (rc)
		return rc;
	rc = guest_rx2_reuse();
	if (rc)
		return rc;
	if (guest_rx2.irq != rx_hw.irq || guest_rx2.irq == ctl->switch_irq ||
	    guest_rx2.port != &guest_port || guest_rx2.dma != &rx2_dev->dev ||
	    guest_source.lock != &guest_poller.lock ||
	    uf_rx2_bind(&guest_rx2, ctl, gmac, &guest_gate, &guest_route) != -EBUSY ||
	    guest_rx2_setup() || guest_tx_preflight() || guest_rx2_conflict())
		return -EPROTO;
	rx_hw.status = GUEST_MGMT | GUEST_LAN;
	rc = uf_rx2_unbind(&guest_rx2, ctl);
	if (rc != -EBUSY || guest_rx2.owner != ctl || !guest_source.map ||
	    rx_hw.acks || rx_hw.status != (GUEST_MGMT | GUEST_LAN) || guest_rx2_conflict())
		return -EPROTO;
	rx_hw.status = 0;
	previous_irq = guest_rx2.registration;
	first = guest_rx2.irq_data;
	if (guest_rx2_drift(true) || guest_rx2_residue(RX2_RELEASE, NULL) ||
	    guest_rx2_free() ||
	    guest_rx2.owner || guest_source.map || guest_rx2_stale(ctl, &rx2_lab.released))
		return -EPROTO;
	rc = guest_rx2_renew(first);
	if (rc)
		return rc;
	return guest_rx2_replaced() ?: guest_tx_feedback_setup() ?: guest_feedback_setup() ?: guest_sid_setup();
}

/* A late management event is left behind deliberately after three
 * outages. Keep an unrelated LAN event pending through every attempt. */
static int guest_rx2_late_irq(u64 epoch, bool pending)
{
	unsigned int i, acks = rx_hw.acks, expected = pending ? GUEST_MGMT : 0;
	unsigned long flags;
	int rc;

	ASSERT_RTNL();
	if (rx_hw.status != expected || !rx_hw.masked || !guest_rx_idle())
		return -EPROTO;
	spin_lock_irqsave(&guest_poller.lock, flags);
	rx_hw.status |= GUEST_LAN;
	spin_unlock_irqrestore(&guest_poller.lock, flags);
	for (i = 0; i < 7; i++) {
		switch (i) {
		case 1: line.dma_busy = true; break;
		case 2: guest_poller.armed = true; break;
		case 3: guest_rx->desc[0].opts1 = BIT(31); break;
		case 4: rx_hw.masked = false; break;
		case 5: guest_rx2.storage.layout.base ^= 4; break;
		case 6: ctl->io.power_fault = true; break;
		}
		rc = uf_rx2_retire_irq(&guest_rx2, ctl, i ? epoch : epoch - 1);
		line.dma_busy = guest_poller.armed = ctl->io.power_fault = false;
		guest_rx->desc[0].opts1 = 0;
		rx_hw.masked = true;
		if (i == 5)
			guest_rx2.storage.layout.base ^= 4;
		if (rc != (!i || i == 5 ? -ESTALE : -EBUSY) ||
		    rx_hw.status != (expected | GUEST_LAN) || rx_hw.acks != acks) {
			pr_err("Guest RX2 retirement case %u returned %d\n", i, rc);
			return -EPROTO;
		}
		rx2_lab.unsafe++;
	}
	rc = uf_rx2_retire_irq(&guest_rx2, ctl, epoch);
	if (rc != (pending ? 0 : -EAGAIN) || rx_hw.status != GUEST_LAN ||
	    rx_hw.acks != acks + pending || !guest_rx_idle() ||
	    (pending && uf_rx2_retire_irq(&guest_rx2, ctl, epoch) != -EALREADY) ||
	    guest_raise(GUEST_LAN) || rx_hw.status || rx_hw.acks != acks + pending) {
		pr_err("Guest RX2 late IRQ retirement returned %d, pending=%d, status=%u\n",
		       rc, pending, rx_hw.status);
		return -EPROTO;
	}
	rx2_lab.preserved++;
	rx2_lab.retired += pending;
	return 0;
}

static int guest_rx2_checks(char *buf, const struct kernel_param *param)
{
	if (tx_lab.refused != 12 || tx_lab.aborted != 6 || tx_lab.live != 4 ||
	    tx_lab.retained != 2 || tx_lab.admitted || tx_lab.busy || !tx_lab.opens ||
	    tx_lab.opens != tx_lab.closes || guest_rx2.tx.open || guest_rx2.tx.closing) {
		pr_err("Guest OMCC TX admission %u abort %u live %u retained %u opens %u closes %u\n",
		       tx_lab.refused, tx_lab.aborted, tx_lab.live, tx_lab.retained,
		       tx_lab.opens, tx_lab.closes);
		return -EPROTO;
	}
	if (rx2_lab.invalid != 20 || rx2_lab.foreign != 16 || rx2_lab.released != 8 ||
	    rx2_lab.direct || rx2_lab.blocked != 36 || rx2_lab.attached != 4 ||
	    rx2_lab.retired != 3 || rx2_lab.preserved != 4 || rx2_lab.unsafe != 28)
		return -EPROTO;
	return sysfs_emit(buf, "omcctx=v1 refused=%u aborted=%u live=%u retained=%u opens=%u closed=%u\n"
			  "rxops=v1 invalid=%u foreign=%u released=%u blocked=%u attached=%u "
			  "retired=%u preserved=%u unsafe=%u\n",
			  tx_lab.refused, tx_lab.aborted, tx_lab.live, tx_lab.retained,
			  tx_lab.opens, tx_lab.closes,
			  rx2_lab.invalid, rx2_lab.foreign, rx2_lab.released,
			  rx2_lab.blocked, rx2_lab.attached,
			  rx2_lab.retired, rx2_lab.preserved, rx2_lab.unsafe);
}

static const struct kernel_param_ops guest_rx2_checks_ops = { .get = guest_rx2_checks };
module_param_cb(rx_ops, &guest_rx2_checks_ops, NULL, 0400);

/* A retained allocation cannot be reclaimed by waiting on another
 * interrupt, even if the engine reports idle and its mask is correct. */
static int guest_rx2_retention(void)
{
	unsigned int i, writes = ring_lab.writes, acks = rx_hw.acks;
	struct irq_data *data = guest_rx2.irq_data;
	struct uf_gmac_irq_ref registration = guest_rx2.registration;
	struct uf_rx_storage original = guest_rx2.storage;
	int rc;

	ASSERT_RTNL();
	if (uf_rx2_unbind(&guest_rx2, ctl) != -EBUSY)
		return -EPROTO;
	for (i = 0; i < 14; i++) {
		switch (i) {
		case 0: guest_rx2.irq_data = irq_get_irq_data(line.irq); break;
		case 1: guest_rx2.irq = line.irq; break;
		case 2: guest_source.pending = GUEST_LAN; break;
		case 3: guest_rx2.dma = root; break;
		case 4: guest_rx2.registration = previous_irq; break;
		case 5: guest_rx2.storage.ring = NULL; break;
		case 6: guest_rx2.storage.desc++; break;
		case 7: guest_rx2.storage.data++; break;
		case 8: guest_rx2.storage.buffers ^= 4; break;
		case 9: guest_rx2.storage.layout.base ^= 4; break;
		case 10: guest_rx2.storage.layout.count *= 2; break;
		case 11: guest_rx2.storage.layout.stride -= 4; break;
		case 12: guest_rx2.storage.layout.shift++; break;
		case 13: fence_lab.mode = 7; break;
		}
		rc = uf_omcc_retire_rx(ctl);
		if (i == 4) {
			if (guest_rx2_stale(ctl, &guest_irq_stale) ||
			    uf_rx2_halt(&guest_rx2, ctl) != -ESTALE ||
			    uf_rx2_gate(&guest_rx2, ctl, false) != -ESTALE ||
			    uf_rx2_unbind(&guest_rx2, ctl) != -ESTALE)
				return -EPROTO;
			guest_irq_stale += 3;
		}
		guest_rx2.registration = registration;
		fence_lab.mode = 0;
		guest_rx2.irq_data = data;
		guest_rx2.irq = rx_hw.irq;
		guest_source.pending = GUEST_MGMT;
		guest_rx2.dma = &rx2_dev->dev;
		guest_rx2.storage = original;
		if (rc != (i == 0 || i == 1 || i == 13 ? -ENODEV : -ESTALE) ||
		    fence_lab.reads != (i == 13 ? 2 : 0) ||
		    guest_rx->owner != ctl || guest_rx->data[0] != 0xad ||
		    guest_rx->desc[0].opts1 != BIT(31) || ring_lab.writes != writes ||
		    rx_hw.acks != acks || !rx_hw.masked || !guest_source.map)
			return -EPROTO;
		rx2_lab.retained++;
	}
	return 0;
}

static int guest_irq_history(char *buf, const struct kernel_param *kp)
{
	bool live;

	rtnl_lock();
	live = uf_rx2_bound(&guest_rx2, ctl);
	rtnl_unlock();
	if (live || stop_lab.error || stop_lab.stops != 1 || stop_lab.released != 2 ||
	    guest_irq_requests != 2 || guest_irq_foreign != 1 || guest_irq_stale != 11 ||
	    previous_irq.sequence != 1 || stop_lab.prior.sequence != 3 || guest_irq_owner.sequence != 4)
		return -EPROTO;
	return sysfs_emit(buf, "irqowner=v1 requests=%u foreign=%u stale=%u first=%u next=%u\n",
			  guest_irq_requests, guest_irq_foreign, guest_irq_stale,
			  previous_irq.sequence, stop_lab.prior.sequence);
}

static const struct kernel_param_ops guest_irq_history_ops = { .get = guest_irq_history };
module_param_cb(irq_owner, &guest_irq_history_ops, NULL, 0400);

/* Simulate stale metadata while the controller holds RTNL after the ACK.
 * Restore the snapshot before the real admission attempt. */
static int guest_rx2_preopen(struct uf_controller *c)
{
	struct uf_pon_service *s = &c->omcc.service;
	unsigned int i, opens = gate_lab.opens, writes = ring_lab.writes;
	int rc;

	ASSERT_RTNL();
	if (c->state.phase != UF_OPERATION || c->gtc.operational || c->gtc.fault ||
	    s->revision != c->gtc.revision || s->epoch != c->gtc.epoch)
		return -EPROTO;
	for (i = 0; i < 5; i++) {
		switch (i) {
		case 0: c->state.phase = UF_STANDBY; break;
		case 1: uf_channel_flag(&c->gtc.operational, 1); break;
		case 2: uf_channel_flag(&c->gtc.fault, 1); break;
		case 3: s->revision--; break;
		case 4: s->epoch--; break;
		}
		rc = uf_rx2_gate(&guest_rx2, c, true);
		c->state.phase = UF_OPERATION;
		uf_channel_flag(&c->gtc.operational, 0);
		uf_channel_flag(&c->gtc.fault, 0);
		s->revision = c->gtc.revision;
		s->epoch = c->gtc.epoch;
		if (rc != -ENOLINK || gate_lab.opens != opens || ring_lab.writes != writes ||
		    management.open || !rx_hw.masked || guest_gate.uncertain)
			return -EPROTO;
		rx2_lab.refused_open++;
	}
	return 0;
}

static int guest_rx2_summary(char *buf, const struct kernel_param *param)
{
	bool bound;

	rtnl_lock();
	bound = uf_rx2_bound(&guest_rx2, ctl);
	rtnl_unlock();
	if (storage_lab.refused != 4 || storage_lab.retained != 10 || storage_lab.at ||
	    rx2_lab.rejected != 20 || rx2_lab.retained != 14 || !rx2_lab.requested ||
	    rx2_lab.refused_open != 5 || rx2_lab.conflicts != 2 || !bound)
		return -EPROTO;
	return sysfs_emit(buf, "rxstorage=v1 bind=%u unbind=%u\n"
			  "rxowner=v1 refused=%u retained=%u preopen=%u conflicts=%u rebound=1\n",
			  storage_lab.refused, storage_lab.retained,
			  rx2_lab.rejected, rx2_lab.retained, rx2_lab.refused_open, rx2_lab.conflicts);
}

static const struct kernel_param_ops guest_rx2_owner_ops = { .get = guest_rx2_summary };
module_param_cb(rx_owner, &guest_rx2_owner_ops, NULL, 0400);

/* A real dev_close() must reach ndo_stop with the controller detached,
 * before this synthetic GMAC frees the IRQ. Inspect the immutable profiles
 * here, while the active copy still exists. */
static int guest_gmac_stop(struct net_device *dev)
{
	unsigned int acks = rx_hw.acks, writes = ring_lab.writes;
	int rc;

	ASSERT_RTNL();
	if (!rx2_lab.requested)
		return 0;
	if (dev != gmac || netif_running(dev) || ctl->net.conduit || ctl->io.running ||
	    !uf_rx2_bound(&guest_rx2, ctl) || guest_gate.ring != &guest_rx2.reserved_ring ||
	    guest_gate.ring->feedback != &guest_rx2.feedback ||
	    !uf_tx_feedback_same(&guest_rx2.tx_feedback, &guest_tx_feedback))
		stop_lab.error = -EPROTO;
	if (!stop_lab.stops) {
		stop_lab.prior = guest_rx2.registration;
		stop_lab.feedback = guest_rx2.feedback;
		stop_lab.fences = guest_rx2.fences;
		closed_readbacks = guest_rx2.readbacks;
	}
	rc = guest_rx2_free();
	if (rc || guest_gate.ring != &feedback_ring || rx_hw.acks != acks || ring_lab.writes != writes)
		stop_lab.error = rc ?: -EPROTO;
	stop_lab.stops++;
	if (stop_lab.error)
		pr_err("Guest GMAC stop %u failed %d, release %d\n", stop_lab.stops, stop_lab.error, rc);
	return 0;
}

/* Reuse the allocation, never the old registration, ring copy or source.
 * The controller's independent power fault must survive the new claim. */
static int guest_gmac_reopen(void)
{
	int rc;

	ASSERT_RTNL();
	if (stop_lab.error || stop_lab.stops != 1 || stop_lab.released != 2 || stop_lab.reopened ||
	    !ctl->io.power_fault || !netif_running(gmac) || rx2_lab.requested || guest_rx2.owner ||
	    guest_gate.ring != &feedback_ring || feedback_ring.feedback || guest_source.map ||
	    !uf_gmac_irq_original(&stop_lab.prior, &guest_port))
		return -EPROTO;
	rc = guest_rx2_request();
	if (rc)
		return rc;
	if (uf_gmac_irq_original(&stop_lab.prior, &guest_port))
		return -EPROTO;
	feedback_ring.feedback = &stop_lab.feedback;
	rc = guest_rx2_acquire(&guest_format);
	feedback_ring.feedback = NULL;
	if (rc || !uf_rx2_bound(&guest_rx2, ctl) || guest_rx2.registration.sequence != 5 ||
	    guest_rx2.storage.desc != guest_allocation.desc || guest_rx2.storage.data != guest_allocation.data ||
	    guest_rx2.fences || guest_rx2.readbacks || guest_rx2.data)
		return rc ?: -EPROTO;
	stop_lab.reopened++;
	return 0;
}

/* Faults here precede the second real ndo_stop. They probe the exact
 * owner operation, without revoking its IRQ between independent cases. */
static int guest_stop_faults(void)
{
	unsigned int acks = rx_hw.acks, writes = ring_lab.writes, i;
	const struct uf_gmac_irq_ref *ref = &guest_rx2.registration;

	ASSERT_RTNL();
	if (ctl->net.conduit || !uf_rx2_bound(&guest_rx2, ctl) || !guest_rx_idle() ||
	    guest_tx.data.pon || guest_tx.pending || guest_tx.data_pending || rx_hw.status ||
	    !rx_hw.masked || !stop_lab.reopened || stop_lab.retained)
		return -EPROTO;
	for (i = 0; i < 8; i++) {
		struct uf_gmac_irq_ref r = *ref;
		int rc;

		switch (i) {
		case 0: r = stop_lab.prior; break;
		case 1: r.owner = NULL; break;
		case 2: guest_tx.pending = 1; break;
		case 3: guest_tx.data_pending = 1; break;
		case 4: guest_tx.data.pon = ctl->net.pon; break;
		case 5: rx_hw.status = GUEST_LAN | GUEST_MGMT; break;
		case 6: guest_poller.armed = true; break;
		case 7: guest_rx->data[0] = 1; break;
		}
		rc = uf_rx2_before_stop(&guest_port, &r);
		if (rc != (i < 2 ? -ESTALE : -EBUSY) || rx_hw.acks != acks ||
		    ring_lab.writes != writes || !uf_rx2_bound(&guest_rx2, ctl) ||
		    rx_hw.status != (i == 5 ? (GUEST_LAN | GUEST_MGMT) : 0) ||
		    guest_rx->data[0] != (i == 7)) {
			pr_err("Guest GMAC stop refusal %u returned %d\n", i, rc);
			return -EPROTO;
		}
		guest_tx.pending = guest_tx.data_pending = 0;
		guest_tx.data.pon = NULL;
		guest_poller.armed = false;
		rx_hw.status = 0;
		guest_rx->data[0] = 0;
		stop_lab.retained++;
	}
	return 0;
}

static int guest_stop_summary(char *buf, const struct kernel_param *kp)
{
	if (stop_lab.error || stop_lab.attached != 3 || stop_lab.retained != 8 ||
	    stop_lab.released != 3 || stop_lab.stops != 2 || stop_lab.reopened != 1 ||
	    guest_irq_requests != 3 || guest_irq_owner.sequence != 6 || rx2_lab.requested ||
	    guest_rx2.owner || guest_source.map || !ctl->io.power_fault || ctl->io.running)
		return -EPROTO;
	return sysfs_emit(buf, "irqstop=v1 attached=%u retained=%u released=%u stops=%u reopened=%u last=%u\n",
			  stop_lab.attached, stop_lab.retained, stop_lab.released, stop_lab.stops,
			  stop_lab.reopened, guest_irq_owner.sequence);
}

static const struct kernel_param_ops guest_stop_ops = { .get = guest_stop_summary };
module_param_cb(irq_stop, &guest_stop_ops, NULL, 0400);
