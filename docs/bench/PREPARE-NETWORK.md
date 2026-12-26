# GPON-25 to 29 · Network and recording of results

To review the data already measured in QEMU, use `python3 -B openwrt/offline.py --traffic openwrt/examples/traffic.json --qemu-series tests/data/recoveries.zip`. The [measurement guide](OFFLINE-CHECKS.md#traffic-and-recovery-on-qemu) explains what goes into each interval. In the physical test, keep the cable reference and the agreed limits per direction in a record of their own. No virtual machine time constitutes an acceptance limit.

For a new run, use the [QEMU export](../develop/VIRTUAL-KERNEL.md#save-and-replay-a-run) with `--endpoints endpoints.txt --traffic traffic.json --recoveries recoveries.zip`. Check the set with `python3 -B openwrt/gpon/tcp_history.py endpoints.txt --traffic traffic.json --qemu-series recoveries.zip`. The three files must come from the same run. The `v1` format contains the interface counters. `v2` also records the queried routes and the rejected alternative routes. `v3` cross-checks the reception counters after resumption against the ZIP and requires one late discard in each of the four failures. `v4` of the interfaces file also includes the 12 UDP exchanges over the LAN. The version of the interfaces file is independent of the version of the recovery records in the ZIP.

The comparison uses the differences in the base interface counters during each round. Upstream, check TX of `pon0`, RX of `ufwan0` and completed descriptors. Downstream, check TX of `ufwan0`, RX of `pon0` and admitted frames. A new error or discard invalidates the round. The total includes control traffic. For useful throughput, see the application bytes and times in the JSON.

## GPON-25 · Separate TCP load, retransmissions and control

In the `endpoints=v5` format, the [collector](../../openwrt/gpon/uf_tcp_stats.h) measures the same connection of each round at both ends. There are three `TCP_INFO` readings, one after opening, another after the sequential transfers and another after the simultaneous send. The collector waits until both sockets have no data in the send queue and no unacknowledged segments. The readings precede the closing of the connection.

To view the recorded round, run at the project root.

```sh
python3 -B openwrt/gpon/tcp_history.py tests/data/tcp-endpoints.log \
  --traffic tests/data/tcp-traffic.json \
  --qemu-series tests/data/tcp-recoveries.zip --csv
```

The output reproduces the table of 44 measurements. Omit `--csv` to include the source, the CRC32 and the simulation indication in JSON. For a new capture, use the trio of files from the same test. Formats v1 to v4 do not have these counters and the command rejects them.

| Table columns | Interpretation |
| --- | --- |
| Round, session, revision, generation, interface and index | Correlate the connection with the service. The binding reading before and after must be the same. |
| Start and end of collection | Interval in nanoseconds on the guest's monotonic clock. Includes the wait for acknowledgments. The second window also contains UDP tests, which are not counted in the TCP counters. |
| Load duration and useful rate | The application time covers each sequential transfer or the shared simultaneous load window. The calculation uses useful bytes multiplied by 8,000,000 and divided by the duration in ns. The output in kbit/s drops the final fraction. |
| Sent, acknowledged, received and retransmitted | Subtract the retransmitted bytes from the sent bytes. The result must match the useful bytes acknowledged by the sender and received at the destination. |
| Segments | The data segments include repetitions. The difference from the total indicates the segments without data. The comparison requires the same number of segments at both ends and no aggregation. |

The DMA comparison also reserves room for the MTU, echo, simultaneous send and DNS datagrams. The connection opening, ARP and other frames may raise this total. For the bench, separately confirm the MTU, segmentation, aggregation and the scope of the board's counters before comparing with the link times and goals.

## GPON-26 · Wait for the first authorization before requesting IPv4

Use the [router image for the tests](../develop/EMULATION.md#router-image-for-the-tests) in the virtual environment. On its console, run `uf-ipoe await auto` before the first authorization. The installed router does this by itself. Use automatic selection only if there is a single service. For a known delivery, replace `auto` with `untagged` or with the VLAN number confirmed by the carrier. The test VLANs are fictitious.

1. Check for `ipoe=pending` in `/tmp/uf-ipoe/state`. During the wait, the client keeps the original network configuration and does not send DHCP. Ctrl+C or `SIGTERM` cancels it.
2. Simulate O5 and service provisioning. The client waits for the encryption indication and two identical readings at least one second apart. `uf-lease status` lets you check the authorization, the protection and the interfaces. An ambiguous authorization in automatic mode ends the wait.
3. Check the transition to `mode=watch` and `phase=active`. Validate the path to the gateway, DNS and test server through the correct interface. Withdraw the authorization and check that IPv4 is removed before simulating a new generation.

The tests `bash tests/run.sh --ipoe` and `python3 -B tests/vm/test_vm.py --ipoe --native-tools` exercise the wait with a virtual provider. The physical registration and the carrier's service are still pending.

## GPON-26 · Local check of IPv4 routes

[uf-route](../../openwrt/gpon/uf-route.c) is a separate MIPS executable, produced in `work/uf-wifi-build/uf-route`. It is not in the images. The examples below show the virtual lab's inputs. The two commands correspond to different moments of the grant.

```sh
uf-route active pon0.600 198.51.100.101 198.51.100.2 198.51.100.2 198.18.0.53
uf-route withdrawn 198.51.100.2 198.18.0.53
```

* In `active` mode, provide the interface, IPv4 source, directly connected peer, DNS next hop and resolver. Use `-` in place of the next hop if the resolver is also directly connected. The name must be `pon0` or a PON VLAN.
* In `withdrawn` mode, the kernel must report that there is no route to either the peer or the DNS. A route through management, a read error and a change during collection prevent confirmation. The exit code is 0 for the confirmed condition, 1 for a mismatch or inconclusive reading and 2 for invalid arguments.
* The [reader](../../openwrt/gpon/uf_ipv4_route.h) asks the kernel for the IPv4 output chosen for each destination, without imposing a source or interface. It checks both destinations in direct and reverse order, without sending test packets or changing routes. The query covers the test's main table profile. Networks with multiple tables, per-application rules, marking or tunnels require analysis of the real profile.
* On the bench, correlate the results with the generation, the lease, the freshly queried DNS and the interface on which the response arrived. Check management and LuCI isolation separately. The route query by itself does not prove filtering, return traffic or access to the service.

## GPON-26 · HTTPS access over the virtual LAN

Run from the root with the three files of a new capture. All of them must belong to the same run.

```sh
python3 -B openwrt/gpon/tcp_history.py endpoints.txt \
  --traffic traffic.json --qemu-series recoveries.zip
```

The `endpoints=v6` format retains the TCP rounds and requires the check of 120 synthetic frames in the [management filter](../../openwrt/gpon/rtl9607c_management.h). On the virtual PON, the filter rejects IPv4 and ARP with a source or destination in the management network 192.168.58.0/24. It depends on an exclusive subnet. It does not cover IPv6, encapsulations or the physical switch configuration. The [change](../../openwrt/gpon/onu-management.patch) is compiled for the test module and the separate MIPS object. The passive image remains without this change.

The [client](../../tests/vm/guest_https.h) queries the LuCI static page over the LAN before, during and after each of the four interruptions. The VM uses a temporary certificate for `uf-wifi-ram` and a direct connection to 192.168.58.1. The check includes the identity by name, HTTP code 200 and the file content. There is no login, CGI or DNS resolution of the test name. The first attempt using the IPv4 identity failed. The image's MIPS generator produced a 16-byte address field for IPv4. Fixing and verifying the image's IP certificate before acceptance is still pending.

## GPON-26 · Diagnosis of DHCPv4 renewal in QEMU

The [checker](../../tests/vm/test_vm.py) compares the MIPS client with the simulated server in the 32-second lease. The expected record in captures with `sidgate=v2` begins at `Lease bound` and ends at `Lease deconfigured`. The other leases fall outside this interval.

* In the first renewal, check the direct request, the new lease of the same address by the same server and `Lease renewed`. If the client reports loss before that, record the number of direct and broadcast requests. This failure prevents passing the test.
* In the second renewal, the server deliberately stops responding. Check the sequence of direct and broadcast requests, the loss declared by the client and the withdrawal of the address. The sum and order must match the server's observation and the `Lease timing` deadlines.
* If there is a mismatch, preserve the run's header and console together. The next measurement must distinguish the server's sending of the response, its arrival at the client interface and the client's processing. The current record does not locate a loss between these points.

## GPON-27 · Delivery on the shared ring

In the [virtual ring](../../tests/vm/guest_ingress.h) test, a frame from the old generation becomes ready after the withdrawal and awaits publication of the new binding. During the interruption and on resumption, the routine must forward two LAN frames to the Ethernet path. The checker compares the RX counters in the three phases and checks the absence of new admission before the load. The [LAN test](../../tests/vm/ip.c) uses an Ethernet pair in another network namespace. It repeats the exchange before, during and after each failure with eight datagrams per direction. Check the phase sequence, the counts, the times and the received content. Input uses the shared ring. The return uses the test's virtual link. The samples cover the observed instants. On the bench, the times and counters of the client connected to the LAN port must demonstrate physical continuity.

| Item | Conditions to agree on before the test | What to keep |
| --- | --- | --- |
| 25 | Authorized traffic pair, VLAN or native service, direction, protocol, quantity, duration, sizes, loss, latency and throughput goals | Ethernet reference under the same conditions, counters from both ends, percentiles and useful throughput. Keep virtual results separate. |
| 26 | Access method, configuration source, IP family, expected route and resolver | Interface, address type without customer data, lease change, selected route and DNS response. Check local and external access separately. |
| 27 | Separate tests of loss of signal, power, saturation, service change, isolation and expired deadline | Instants of failure, block and return, per-session traffic marker, DMA balances and remaining addresses. Use v4 records only for the same VLAN 600 interface with IPv4 in the same boot. A real power cut requires separate records. |
| 28 | Confirm whether the radio is part of the delivery, mode, channel, distance, test pair and a single DHCP source | Result with cable and with radio, loss, throughput and management isolation. The AP's virtual interface does not measure RF. |
| 29 | Associate each attempt with the backlog ID, date, version and environment | Use the [attempt record](../planning/BACKLOG.md#record) and check the copy of [ATTEMPTS.csv](../planning/ATTEMPTS.csv) with `--attempts`. Consult the matrix by version and environment or generate another with `--matrix`. Mark failure, open item or justified waiver. Only update acceptance when there is corresponding evidence. |

## GPON-28 · Scope decision and Wi-Fi client record

Use the [local checker](../../openwrt/wifi_record.py) with a built image. The commands below only read files and print JSON. The [example](../../openwrt/examples/wifi.json) is fictitious.

```sh
python3 -B openwrt/wifi_record.py --model
python3 -B openwrt/wifi_record.py --model ap wds
python3 -B openwrt/wifi_record.py --record openwrt/examples/wifi.json
```

The first template leaves `modes` as `null` until there is a decision. If the delivery waives Wi-Fi because it uses only Ethernet or an external radio, fill in `modes` and `trials` with `[]` and use `ethernet_only` or `external_radio` in `waiver`. For another justification, document the decision in the GPON-28 item. To test only one mode, pass `--model ap` or `--model wds`. Keep a local copy and check it with `--record`. Do not include SSID, keys, client names or addresses.

Record each mode separately, with the fiber disconnected, management isolated, local DHCP and HTTPS turned off and the same test station with no alternative route. The radio must start and end turned off. In AP mode, use only one active LAN for the test network. In the repeater, keep all LANs disconnected and check in each phase the WDS pair, the four addresses and the forwarding of the client through the bridge.

1. Record the initial phase without drop or return instants. Repeat the verifications after the link loss and return and after an interruption of the local AP.
2. Use the same monotonic clock in milliseconds throughout each mode. Record the drop, the return and the confirmations of association, valid external lease and bidirectional traffic. Even if the association or address was kept, use the time of the new confirmation. Verify a single DHCP source and DNS in each phase.
3. Count test packets sent and received without duplicates, per phase and per direction. Upstream starts at the client. The checker calculates the losses and requires delivery in both directions. Compare the losses with the test goals. The resumption interval begins at the return of the link or the AP and ends at the traffic confirmation. Leave `resume_limit_ms` as `null` if there is no agreed goal.

The `physical_trial` output field remains false. The check validates the consistency of the record and leaves the over-the-radio proof to the bench.
