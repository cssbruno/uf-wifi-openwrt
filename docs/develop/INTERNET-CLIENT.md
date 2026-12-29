# Internet client and sharing

[uf-ipoe](../../openwrt/gpon/uf-ipoe) asks for the address, sets the route and the name servers, and starts the sharing. On the installed router it starts by itself with the data of the page **Internet**. On the [router image for the tests](EMULATION.md#router-image-for-the-tests) you start it on the page **Internet on the ONU** or on the console.

## DHCPv4 on the GPON interface

The foreground command is `uf-ipoe {run|watch|await} {auto|untagged|VID}`. Use `run` or `watch` when a grant already exists. All modes require O5, verified GEM settings, a running guard and a clean interface. The supervisor leaves the ONU identity and the transceiver unchanged.

Before the first grant, run `uf-ipoe await auto`. Use `auto` only for a single service. For a known handoff, replace it with `untagged` or the provider's VID. The request holds one lock in RAM. It creates no VLAN, starts no DHCP client and leaves routes, DNS and forwarding unchanged while waiting.

The client accepts an independent GEM reading (`encrypted=0` or `encrypted=1`). On the UF-WIFI rev. A without an independent reader, it also accepts `encrypted=?` when the same binding ends in `olt_config=0` or `olt_config=1`. This means the [driver checked an explicit OLT order against the chip](../driver/SERVICES.md#reading-a-provisioned-service). A default setting alone keeps DHCP and PPPoE on hold. After a loss the new generation needs its own check.

A blocked guard, a changed parent, a routing or resolver conflict, or an ambiguous automatic selection ends the wait. Two identical observations of an eligible binding, guard and handoffs at least one second apart move the request into `watch`. The supervisor rechecks the selected interface and authorization before starting the client.

- `uf-ipoe watch auto` selects the only authorized service. If several exist, the client refuses to guess or probe. A single grant alone cannot identify which service the provider uses for internet.
- `uf-ipoe run untagged` requests a lease directly on the already active `pon0`. The client leaves the parent up when it exits.
- `uf-ipoe watch 303` selects an explicitly authorized VLAN in 1–4083. The client can reuse an idle interface or create a temporary one. It only removes a temporary VLAN it created after checking its parent, interface index, flags and address count. The boot VLAN 600 must already exist.

When the provider's DHCP server starts late, `run` stops after one unsuccessful cycle. In `watch` mode, the same BusyBox client waits 15 seconds between cycles of up to four discovery packets, spaced three seconds apart. Retries stay on the authorized service while O5 remains valid. A local conflict, a malformed offer or a stopped DHCP process ends the session.

On withdrawal, `run` clears the lease and exits. `watch` stops the old DHCP client, removes its address and route, restores the resolver and closes a tagged interface. It waits for a strictly newer generation on the same interfaces, keeping the lock. The VLAN worker retains the selected learned interface by VID and interface index until the supervisor exits. A change to another service stops automatic selection. Press Ctrl+C or send `SIGTERM` to stop a foreground client, including while waiting.

The waiting client remembers the highest generation it has seen, including a pending grant seen only once while the old session was still active. A temporary `binding=unavailable` preserves that limit. For example, if generation 9 was active and 11 is pending, a delayed confirmation for 10 cannot start DHCP or PPPoE. Generation 11 can start once its own GEM check succeeds.

On the installed fiber image, [uf-online](../../openwrt/fiber/uf-online) remembers the first confirmed automatic selection in RAM across client restarts. It retries only when that same service is the sole offer, including when the original service was untagged. Restarting the internet supervisor clears the selection and lets it accept a new sole offer.

The [driver](../../openwrt/gpon/onu-ipoe.patch) exposes `/sys/class/net/pon0/onu_handoffs` as a read-only snapshot. After `handoffs=v1 generation=N`, each entry contains `VID:ifindex:up:carrier:ipv4_count:stale`. The first entry uses 0 for an authorized untagged service. Tagged entries follow in ascending order. Index 0 means the interface is absent. An inactive grant returns `handoffs=unavailable`. The existing `onu_wan` diagnostic still reports only VLAN 600.

The supervisor checks the grant around the WAN reading and during lease installation. It validates the address, subnet, gateway, lease duration and DNS servers from BusyBox `udhcpc`. A DNS server that cannot work, such as `0.0.0.0`, is left out. If none is left, the ONU uses `1.1.1.1` and `9.9.9.9`. The owner's saved servers still come first for the LAN. An existing default route or populated resolver blocks startup and recovery. The [management subnet filter](../../openwrt/gpon/onu-management.patch) keeps the addresses of the LAN off the fiber.

Before publishing the DNS settings, at renewal and while the lease is active, the MIPS [lease checker](../../openwrt/gpon/uf-lease.c) checks the interface index, assigned IPv4 address and prefix. It asks the kernel which route would reach the gateway and each installed resolver, repeating the lookups in reverse order without forcing the source address or interface. The gateway can lie outside the subnet, and the address can stand alone (`/32`) or be one of a pair (`/31`). The default route then carries the flag `onlink`. An offer without a mask counts as a lone address. Local resolvers must be directly reachable. Remote resolvers must use the leased gateway. A more specific route can break these checks even if the default route and resolver file are unchanged. It also requires a single default route, through this gateway and with the expected metric. The supervisor separately checks the lease expiry and the resolver contents.

The authenticated page reads a temporary `/tmp/uf-ipoe/state` record. It only reports a configured lease when the generation, VID, interface index, carrier and IPv4 count agree with the live driver. These local route checks send no traffic. Establishing public internet access requires an independent end-to-end test.

## PPPoE with a user name and password

On the installed router, type the login on **Internet**. To start a session on the console of the test image, write the user name and the password on two lines of a private file:

```sh
mkdir -m 700 /tmp/uf-pppoe
(umask 077; vi /tmp/uf-pppoe/login)
UF_IPOE_ACCESS=pppoe uf-ipoe await auto
```

- **Login** — Each field accepts up to 63 printable ASCII characters without spaces. The file stays in RAM. The panel removes it when you stop the session. Neither field appears on a command line, in the page, in the service manager or in the state file.
- **Session** — `pppd` runs over the granted service, tagged or untagged. It answers PAP or CHAP, whichever the server requests. The MTU is 1492 and the firewall limits TCP segments to 1452 bytes. IPv6 is not requested, and it is turned off on the GPON link while connected. Only the [fiber image for bank 1](../features/IPV6.md) can ask for it.
- **Retries** — In `watch` and `await` modes the ONU redials 2 seconds after the end of a session that worked for a minute. It waits 15 seconds after a shorter one, after a call without an answer, which ends after 9 seconds, and after the page itself hung up to turn the laser off. It waits 60 seconds after a refused login. The log has one line for a row of equal failures. `run` ends after one session. When the server renegotiates an open session, the ONU installs the address and the sharing again. If its check, once a second, meets the interface before pppd has finished, it redials instead. It also redials when the session is up but its address did not reach the supervisor within ten seconds, for example with a full `/tmp`. A DHCP client whose answer cannot be stored is stopped, so that the next start asks again. If the provider withdraws or renews the grant while the ONU installs an address, the ONU takes the change back and goes on with the next grant. When a DHCP renewal changes only the DNS servers, the ONU passes the new ones on to the LAN and keeps every connection.
- **Isolation** — The GPON driver cannot inspect IPv4 inside PPPoE. [uf-ppp](../../openwrt/gpon/uf-ppp) installs equivalent rules for `ppp-wan` before dialing and removes them after the interface is gone.

PPPoE replaces only the DHCP step. It does not register the ONU with the OLT.

## Sharing

The [router supervisor](../../openwrt/gpon/uf-router) keeps global IP forwarding off. It installs an IPv4 nftables table, enables forwarding only on `br-lan` and the selected PON or PPP interface, and masquerades client traffic from `192.168.58.2` through `192.168.58.254`, so devices with a fixed address work too. The return path requires tracked NAT traffic. The AP uses the LAN bridge. The PON remains outside that bridge. The address filter does not authenticate individual clients.

The LAN DHCP server advertises `192.168.58.1` as the gateway and up to two upstream DNS servers during sharing. They stay on offer while the session is down, so that a device that renews then has internet again as soon as the session is back. Nothing is forwarded meanwhile. Stopping the supervisor restores management-only offers. LAN leases last two minutes. While sharing is closed, clients renew every 15 seconds, so they learn of other DNS servers and of the first opening soon. After a restart the server confirms the addresses that clients still hold. If it dies, `procd` starts it again after five seconds. The session and its connections go on meanwhile, and end only if the server stays away for a minute. The ONU does not run a DNS proxy.

Established TCP and UDP connections use the nftables software fast path. It skips the forward chain, the routing lookup and the bridge in both directions. The GPON driver still checks the generation and VLAN of every frame. A connection enters with the first packet that the client sends after an answer, so a DNS question and its answer never do. A Wi-Fi network added on the panel takes part too, even during a session. Closing the service removes the fast path and its table. The kernel is built with `-O2`, and frames from the LAN are handed to the second core. In QEMU, 4,000 packets of 1,492 bytes took about 40% less time upstream and less than half downstream. That says nothing about the rate of the board.

All devices together can hold 16,384 connections. The kernel's own choice for this RAM is 4,096, and one computer with file sharing can fill that for hours. No device could then open a page.

The firewall permission expires within ten seconds without a refresh from the supervisor. A separate process looks every second and then closes the fast path, so a hung or killed supervisor does not leave it open. A supervisor that goes on after a stall opens the fast path again. If the process is killed abruptly, its client, route, DHCP options, lock and inactive rules remain until the next session, which removes them before it starts. The same happens if a command fails during the cleanup. Use the panel's stop action or `SIGTERM` for normal cleanup.

The [fault test](../../tests/image/test_sharing.py) runs the DHCP, PPPoE and LAN4 supervisors on a pretend board. In turn, each command fails, meets `SIGTERM` or meets `SIGKILL`. The LAN may never be forwarded without its rules, and the next start must work and leave nothing. `bash tests/run.sh` takes a sample of the commands and `--full` takes them all. See [test results](../bench/RESULTS.md#router-profile).
