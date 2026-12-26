# Tests on emulated MIPS

## Router image for the tests

The base of both images for bank 1, without flash, saved settings or a laser. Radio and internet start disabled. The programs that emulated MIPS runs come from it. **It cannot be installed.** The installer does not know it.

The isolated network tests use Bubblewrap, iproute2, ethtool, dnsmasq, nft, unshare, nsenter and a static MIPS emulator, on a kernel with nftables, bridge, VLAN, connection tracking and IPv4 masquerade. The last command builds a separate minimal Malta kernel with four logical CPUs. It also routes [1,024 connections](../../tests/vm/test_flows_vm.py) and checks PPPoE against a [simulated server](../../tests/vm/test_pppoe_peer.c), including a [difficult one](../../tests/vm/test_pppoe_faults_vm.py): two servers, lost and refused answers, silence, forged hangups, other packet sizes and new addresses.

```sh
bash openwrt/build.sh --router
python3 -B openwrt/router.py
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash tests/run.sh --ipoe
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash tests/run.sh --router
UF_QEMU_SYSTEM_MIPS="$(command -v qemu-system-mips)" bash tests/vm/build-router.sh
```

The output is `work/uf-wifi-build/router/UF-WIFI-ROUTER-TEST.uImage`. The [router checker](../../openwrt/router.py) verifies the kernel configuration, addresses, device tree, nftables libraries, scripts and boot policy. The simulated service has no provider VLAN: 303, 600 and 4083 are test values.

The [test](../../tests/image/test_ipoe.py) starts two isolated Linux networks inside Bubblewrap. The extra administrative capability in the private user namespace allows the second network namespace. Each network starts with only loopback. A virtual Ethernet pair carries untagged traffic or VLAN 303, 4083 or 600 to a local DHCP, DNS and HTTP server. The harness supplies synthetic driver attributes and reads the actual link and address state. It checks the kernel route, resolves a test name with the MIPS client and retrieves a page from a reserved test address. No packets go to a public resolver or website.

Allow several minutes for the VLAN 600 tests. The test pauses the provider before the first lease and again during a two-minute lease, keeping the GPON grant unchanged. It checks that the old address, route and DNS settings disappear before access resumes. Separate trials change the route to a resolver, withdraw the grant or replace it directly. The test also checks that old grants, late DHCP callbacks and a competing supervisor cannot restart the old session.

To exercise the kernel driver with the same client, install the [virtual kernel test dependencies](VIRTUAL-KERNEL.md) and run this separate test.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" python3 -B tests/vm/test_vm.py --ipoe
```

The [diskless guest](../../tests/vm/guest_ipoe.h) runs the packaged `uf-ipoe` unchanged on a temporary RAM filesystem. The MIPS shell and DHCP client use the guest driver's live sysfs readings. Native guest `ip` configures the network. The packaged MIPS `uf-lease` checks the resulting routes via netlink. On slower hosts, add `--native-tools` to `--ipoe` to use native text and file utilities in the guest. The shell, `udhcpc`, `uf-lease`, grant checks, packet checks and deadlines stay the same. The guest first checks that the client refuses an idle service. Only the client configures the WAN. An isolated peer serves DHCP and DNS. The test sends UDP in both directions and opens a TCP connection to the address returned by DNS, outside the local subnet.

The guest starts `await untagged` before provisioning. It checks the pending state, a silent DHCP peer, the original resolver and the absence of routes to the gateway and DNS server. After authorization, the guest checks DHCP, DNS, TCP and cleanup on untagged `pon0` and a newly created `pon0.303` while VLAN 600 stays down. On VLAN 600 the guest tests `run` through signal loss, supply loss and a switch isolation fault. It tests `watch auto` through a watchdog timeout. Each withdrawal must stop traffic, remove the address and default route, restore the resolver and preserve the management route. The host compares packet counts from both Linux interfaces with TX descriptor completions and accepted RX frames.

After the watchdog timeout, the guest holds the upstream peer's test VLAN down while measuring stale frame rejection on the shared RX ring. It checks that the peer's transmitted packet count does not change in this interval. The ONU supervisor keeps running independently. After the peer reopens, the same supervisor must obtain a different IPv4 address and DNS server on a newer grant. The guest checks DNS and two-way TCP traffic over the new route, sends `SIGTERM` and verifies cleanup. Runs with `--ipoe` cannot use the capture, replay or export options.

## Optional MIPS emulation

After building the `--router` image, install Bubblewrap and a static big-endian MIPS user-mode emulator on a Linux host with unprivileged user namespaces. Run as an ordinary user. If the emulator is outside the search path, set `UF_QEMU_MIPS` to its absolute path.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash tests/run.sh --mips
```

The suite runs in a separate user and network namespace. The guest sees UID 0 for local ubus access and temporary directories for runtime files. The tests use the image's BusyBox shell, UCI, jsonfilter, ucode, ubus daemon and client. The [GPON tests](../../tests/driver/test_mips.py) use synthetic driver files and a private Unix socket. The [Wi-Fi and Ethernet tests](../../tests/image/test_wifi.py) simulate radio, bridge, netifd and link responses. This checks userspace behavior without booting the kernel or transmitting frames.

To exercise Linux bridge address changes, packet forwarding and DHCP, install iproute2 with `/usr/bin/ip`, `awk` and a host-native `dnsmasq`. Use the same unprivileged account.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash tests/run.sh --bridge
```

The [bridge test](../../tests/image/test_bridge.py) checks that only loopback exists in a separate network namespace before creating a temporary bridge. The image's MIPS BusyBox changes its MAC twice and restores the initial address. The host's `ip` tool runs inside that namespace to verify each result. The test uses simulated board paths and carrier readings. It has no access to the PC's network interfaces.

Bubblewrap grants NET_ADMIN, NET_RAW and NET_BIND_SERVICE inside the private namespace for this test. Four virtual LAN ports and one virtual AP bridge port exchange frames with 1,500-byte payloads. Each port goes down and returns. The test waits for forwarding, relearns each source and checks 24 unicast frames per directed pair (64, 512 and 1,514 bytes). All 20 pairs must deliver in order without additional copies on other ports or PON. The host daemon uses the lease policy extracted from the image's [init script](../../openwrt/luci/init). The test checks five distinct DHCP leases, address retention after recovery, absence of router and DNS options and separation from a sixth PON link. It does not use a radio or test Wi-Fi association.

The concurrent bridge test runs before the outages, with each port down in turn, and after all recoveries. One sender per active peer exchanges 48 frames per directed path. It checks ordering and contents per path, listens for stray copies on all sockets and compares both ends of each active veth with Linux packet, byte, error and drop counters. Each run delivers 4,800 test frames across seven intervals. The reported time includes thread scheduling and receive processing on the host. It cannot measure the board's DMA or radio performance.
