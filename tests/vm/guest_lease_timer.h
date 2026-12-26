/* SPDX-License-Identifier: GPL-2.0-only */
/* Persistent udhcpc, one uninterrupted virtual GPON grant. The parent
 * applies only validated notifications from the guest's callback. */
static void apply_lease(int base, int remote, const struct guest_lease *lease,
			const struct guest_lease *previous, unsigned int generation,
			const char *phase)
{
	struct sockaddr_in address = { .sin_family = AF_INET, .sin_addr = lease->ip };
	struct sockaddr_in server = { .sin_family = AF_INET, .sin_addr = lease->router };

	CHECK(wan_read(1, 1, !!previous, NULL) == generation);
	if (previous) {
		CHECK(previous->ip.s_addr == lease->ip.s_addr && previous->dns.s_addr != lease->dns.s_addr);
		dns_route(WAN_NAME, previous->router, previous->dns, 0);
		require_no_route(previous->dns);
	} else {
		require_no_route(lease->router);
		close(endpoint(WAN_NAME, &address, SOCK_DGRAM));
	}
	routed_dns(base, remote, WAN_NAME, address, server, lease, KEEP_ROUTE);
	CHECK(wan_read(1, 1, 1, phase) == generation);
}

static void clear_lease(const struct guest_lease *lease, unsigned int generation, const char *phase)
{
	CHECK(wan_read(1, 1, 1, NULL) == generation);
	dns_route(WAN_NAME, lease->router, lease->dns, 0);
	guest_address("del", lease->ip, "/24", WAN_NAME);
	require_no_route(lease->router);
	require_no_route(lease->dns);
	const struct uf_route_plan none = { .peer = lease->router, .resolver = lease->dns };
	CHECK(!uf_route_check(&none, uf_route_lookup));
	CHECK(wan_read(1, 1, 0, phase) == generation);
}

static void lease_timer_test(int base, int remote, int server, unsigned int generation)
{
	struct guest_lease offer = make_offer(121, 54, TIMER_LEASE);
	struct guest_lease first, renewed, fresh;
	struct pollfd fds[] = { { .fd = server, .events = POLLIN }, { .events = POLLIN } };
	unsigned int unicast = 0, broadcast = 0;
	unsigned long long start, renew_ms, retry_ms = 0, rebind_ms = 0, deconfig_ms, checked_ms;
	char mac[6];
	pid_t client;

	alarm(100);
	CHECK(open_wan(mac) == generation);
	client = start_client(&fds[1].fd, 1);
	discover(server, &offer, mac);
	start = clock_ns();
	read_event(fds[1].fd, BOUND, &offer, &first);
	apply_lease(base, remote, &first, NULL, generation, "Lease bound");

	/* No signals or clock adjustments. Wait for the client to renew on
	 * its own, keeping its IPv4 address but replacing the resolver. */
	offer = make_offer(121, 55, TIMER_LEASE);
	CHECK(poll(fds, 2, 26000) == 1 && fds[0].revents == POLLIN);
	CHECK(!dhcp_exchange(server, &offer, mac, NULL, 3, 1, 1));
	renew_ms = (clock_ns() - start) / 1000000ULL;
	start = clock_ns();
	read_event(fds[1].fd, RENEW, &offer, &renewed);
	apply_lease(base, remote, &renewed, &first, generation, "Lease renewed");

	/* Keep the physical model and the IP peer up. Withhold every reply
	 * until the client's own deconfig event, including rebinding. */
	for (;;) {
		CHECK(poll(fds, 2, 26000) > 0);
		if (fds[1].revents == POLLIN) {
			unsigned char head[243];

			/* Drain any earlier REQUEST first, but leave DISCOVER
			 * for the next phase. Option 53 is always first. */
			if (fds[0].revents != POLLIN)
				break;
			CHECK(recv(server, head, sizeof(head), MSG_PEEK) == sizeof(head));
			if (head[242] != 3)
				break;
		}
		CHECK(fds[0].revents == POLLIN && unicast + broadcast < 20);
		if (dhcp_exchange(server, &renewed, mac, NULL, 3, 1, 0)) {
			if (!broadcast)
				rebind_ms = (clock_ns() - start) / 1000000ULL;
			broadcast++;
		} else {
			CHECK(!broadcast);
			if (!unicast)
				retry_ms = (clock_ns() - start) / 1000000ULL;
			unicast++;
		}
		CHECK(wan_read(1, 1, 1, NULL) == generation);
	}
	read_event(fds[1].fd, DECONFIG, NULL, NULL);
	deconfig_ms = (clock_ns() - start) / 1000000ULL;
	CHECK(unicast && broadcast);
	clear_lease(&renewed, generation, "Lease deconfigured");

	/* udhcpc may deconfigure early. Continue withholding offers through
	 * the advertised expiry, checking every rediscovery for a clean WAN.
	 * Never acknowledge a queued request from the previous lease. */
	for (;;) {
		unsigned char xid[4];
		unsigned long long elapsed = (clock_ns() - start) / 1000000ULL;
		int rc;

		if (elapsed >= TIMER_LEASE * 1000)
			break;
		rc = poll(fds, 2, TIMER_LEASE * 1000 - elapsed);
		CHECK(rc >= 0 && !fds[1].revents);
		if (rc) {
			CHECK(fds[0].revents == POLLIN);
			dhcp_exchange(server, &renewed, mac, xid, 1, 0, 0);
			CHECK(wan_read(1, 1, 0, NULL) == generation);
			require_no_route(renewed.router);
			require_no_route(renewed.dns);
		}
	}
	require_no_route(renewed.router);
	require_no_route(renewed.dns);
	CHECK(wan_read(1, 1, 0, "Lease expired") == generation);
	checked_ms = (clock_ns() - start) / 1000000ULL;
	printf("Lease timing renew_ms=%llu retry_ms=%llu rebind_ms=%llu deconfig_ms=%llu "
	       "checked_ms=%llu unicast=%u broadcast=%u\n",
	       renew_ms, retry_ms, rebind_ms, deconfig_ms, checked_ms, unicast, broadcast);

	/* The very same client must discover again without manual restart.
	 * End the trial with an explicit release of the replacement lease. */
	offer = make_offer(122, 56, 120);
	discover(server, &offer, mac);
	read_event(fds[1].fd, BOUND, &offer, &fresh);
	CHECK(fresh.ip.s_addr != renewed.ip.s_addr);
	apply_lease(base, remote, &fresh, NULL, generation, "Lease recovered");
	CHECK(!kill(client, SIGUSR2));
	CHECK(!dhcp_exchange(server, &fresh, mac, NULL, 7, 1, 0));
	read_event(fds[1].fd, DECONFIG, NULL, NULL);
	clear_lease(&fresh, generation, "Lease released");
	CHECK(!kill(client, SIGTERM));
	finish_client(fds[1].fd, client);
	alarm(20);
}
