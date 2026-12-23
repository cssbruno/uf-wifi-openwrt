# Build and run the UF-WIFI RAM image

The only target is the Ubiquiti UF-WIFI rev. 1.0 with an RTL9607C rev. A and 256 MiB of RAM. The build uses the [board device tree](uf-wifi.dts), [kernel configuration](kernel.config) and generic and Realtek patches from [OpenWrt commit 571bfe7](https://github.com/openwrt/openwrt/tree/571bfe73483f99db2f062eea13222155ab0ee35c). The [initramfs builder](ramfs.py) selects big-endian MIPS userspace programs from the OpenWrt 25.12.6 Malta archive. It excludes the Malta kernel and kernel modules.

## 1. Prepare a Linux x86-64 host

Use an unprivileged account and a checkout path without spaces. Install Bash, Python 3.10 or later, GCC, GNU make, binutils, patch, tar, xz, zstd, bison, flex, bc, curl and the OpenSSL, ELF and zlib development headers. Install `hexdump` and `lrzsz` for the radio and YMODEM tests.

Kconfig records the host Rust and LLVM versions in the embedded configuration even for this C driver. The reference uses `rustc 1.100.0` with LLVM 22.1.8. A patch update to 1.100.1 changes `CONFIG_RUSTC_VERSION`. If `work/emulation/rust-pinned/usr/bin/rustc` exists, the build uses that copy with the libraries in `usr/lib64` beside it. On Fedora 44, extract the `rust-1.100.0-1.fc44.x86_64` package into `work/emulation/rust-pinned/` without installing it. To use another matching compiler, set `MAKEFLAGS="RUSTC=/absolute/path/to/rustc"` for the build and include its library directory in `LD_LIBRARY_PATH` if needed. The `--recheck` comparison still requires an exact match.

The build checks the [source archive hashes](sources.sha256) before extraction. It also checks the [radio file hashes](wifi/radio.sha256). If `regulatory.db` and `regulatory.db.p7s` are missing from `work/uf-wifi-build/radio/`, the script copies them from `/lib/firmware/`. If the hashes differ, obtain the matching signed pair before continuing. Keep the checks enabled.

## 2. Build and verify on the host

The first build uses the host OpenSSL CLI and generates a unique local LuCI password in `private/UF-WIFI-LuCI.txt` (mode 0600, outside the release). Preserve this file for byte-for-byte rebuilds. Only the salted password hash enters the firmware. The router generates a fresh TLS key and certificate in RAM on each boot. The LuCI dispatcher, rpcd, HTTPS server and Bootstrap styles come from the pinned rootfs. Only the GPON menu and logout are exposed. The image omits the BPF syscall, BPF JIT and System V IPC to fit the 4 MiB bank.

Use a direct management cable and [LuCI](https://192.168.58.1/). The bridge provides leases in 192.168.58.100–149 with neither a default gateway nor DNS. The HTTPS server binds to 192.168.58.1. The VLAN device stays separate. See [the setup guide](../docs/bench/BENCH-GUIDE.md).

From the repository root, run the following commands. No serial device or live network interface on the UF-WIFI is needed.

```sh
bash openwrt/build.sh --download
python3 -B openwrt/offline.py --comparar openwrt/gpon/exemplo-servico.json
python3 -B openwrt/gpon/guarded.py verify
bash scripts/test.sh --full
bash openwrt/build.sh --recheck
```

- `--download` fetches missing archives. After the first build, omit it to reuse cached sources without downloading anything.
- The [offline checker](offline.py) validates the image independently of USB devices. Omit `--comparar` for image checks alone. The example contains synthetic service records. With `--json`, the result includes an explicit `ensaio_fisico: false` field.
- `--full` includes the image, device tree, serial transfer and radio tests. Run `bash scripts/test.sh` alone for the source-only suite.
- `--recheck` rebuilds in the work directory and compares all three outputs with the previous build. It leaves the existing outputs in place.
- The build defaults to six parallel jobs. Set `JOBS` when running the build script to change that limit.

| Output | Purpose |
| --- | --- |
| `openwrt/UF-WIFI-RAM.uImage` | RAM-only Linux image with a built-in initramfs and appended device tree |
| `openwrt/UF-WIFI.dtb` | The exact device tree embedded in the image |
| [SHA256SUMS](SHA256SUMS) | Hashes of both outputs |

A regular build regenerates the checksum file. Use `git diff HEAD -- openwrt/SHA256SUMS` to compare against the committed reference. Investigate any differences before a hardware test. The upstream device tree emits a known `unit_address_vs_reg` warning for `/soc`.

### RAM candidate

The candidate includes [DHCP/IPoE](#dhcpv4-on-the-gpon-interface), a corrected IPv4 certificate generator for LuCI and the `uf-recover` command. It keeps the radio and WAN disabled at boot and GPON passive. The [recorded image](../docs/reports/REPORT-21d1b9a1.md), checksums and bench kit keep their original paths. Find earlier reports in the [history index](../docs/reports/history/README.md).

Run the following commands from the repository root. Install bzip2 for the Mbed TLS archive. The test needs Bubblewrap, iproute2 and a static big-endian MIPS emulator. The first command downloads missing archives, including Mbed TLS 3.6.7. Use `bash openwrt/build.sh --candidate` for a cached build.

```sh
bash openwrt/build.sh --candidate --download
python3 -B openwrt/candidate.py
bash openwrt/build.sh --candidate --recheck
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash scripts/test.sh --candidate
```

The three outputs are `UF-WIFI-RAM.uImage`, `UF-WIFI.dtb` and `SHA256SUMS` under `work/uf-wifi-build/next/`. The [candidate checker](candidate.py) runs the kernel, device tree and root filesystem checks. It also verifies the updated executables and LuCI files and confirms that IP forwarding is disabled. The build checks all three files in a temporary directory before publishing them locally. With `--candidate --recheck` it compares the rebuild byte for byte and leaves both sets of outputs intact. Using `--recheck` alone still targets the files in `openwrt/`.

- **LuCI** uses the pinned OpenWrt source for `px5g` and the existing runtime libraries. The new generator encodes `192.168.58.1` as a four-byte IPv4 subject alternative name. The test trusts the temporary self-signed certificate only in its client, checks rejection of a different IP and retrieves the packaged start page twice over HTTPS from MIPS `uhttpd`. A browser still needs to trust the fresh certificate for each boot.
- **Wi-Fi** recovery is manual. Run `uf-recover` without arguments inside the candidate to check an existing session created by `uf-ap`. Disabled and healthy sessions stay unchanged. A failed link gets one restart with an eight-second teardown limit and a readiness check for up to 15 seconds in AP mode or 40 seconds in WDS mode. A cable conflict in WDS or a failed restart triggers shutdown and removal of the managed key. The command refuses pending UCI edits and leaves an externally changed profile intact. Radio responses are simulated in this test. Client forwarding still needs physical verification.

For a bridge test with the candidate's own `uf-ap` and `uf-recover`, install the [bridge test dependencies](#optional-mips-emulation) and run the following command.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash scripts/test.sh --candidate --bridge
```

The test detaches a virtual AP from the Linux bridge while the simulated radio reports a healthy AP. It checks loss of DHCP, runs the MIPS recovery command and verifies the lease and forwarding on all 20 paths. A second attempt injects a failure after the port rejoins. The command must remove the port again and restore the disabled profile while the wired LAN keeps working.

### DHCPv4 on the GPON interface

The candidate's [IPoE client](gpon/uf-ipoe) terminates IPv4 on the UF-WIFI. Keep fiber disconnected. Physical optical activation and the provider's handoff remain unverified. VLANs 303, 600 and 4083 are test values.

For a simulated service, open [Internet na ONU](https://192.168.58.1/cgi-bin/luci/admin/network/ipoe) over the management LAN in the RAM candidate. After login, select the service and whether to reconnect, then press **Iniciar DHCP**. Refresh to check the IPv4 status. **Parar DHCP** stops the panel's client even after a withdrawal. The [controller](luci/ufipoe.uc) rechecks the grant generation on submission and requests one temporary procd instance. The selection does not persist across boots.

The foreground command is `uf-ipoe {run|watch|await} {auto|untagged|VID}`. Use `run` or `watch` when a grant already exists. All modes require O5, known encryption state, a running guard and a clean interface before DHCP. Boot remains passive. The supervisor leaves the ONU identity and the transceiver unchanged.

Before the first grant, choose **Aguardar O5 e iniciar DHCP** in LuCI or run `uf-ipoe await auto`. Use `auto` only for a single service. For a known handoff, replace it with `untagged` or the provider's VID. The request holds one lock in RAM. It creates no VLAN, starts no DHCP client and leaves routes, DNS and forwarding unchanged while waiting. Use **Parar DHCP e cancelar espera** to cancel a LuCI request.

An unknown encryption flag delays startup. A blocked guard, a changed parent, a routing or resolver conflict, or an ambiguous automatic selection ends the wait. Two identical observations of an eligible binding, guard and handoffs at least one second apart move the request into `watch`. The supervisor rechecks the selected interface and authorization before starting DHCP.

- `uf-ipoe watch auto` selects the only authorized service. If several exist, the client refuses to guess or probe. A single grant alone cannot identify which service the provider uses for internet.
- `uf-ipoe run untagged` requests a lease directly on the already active `pon0`. The client leaves the parent up when it exits.
- `uf-ipoe watch 303` selects an explicitly authorized VLAN in 1–4083. The client can reuse an idle interface or create a temporary one. It only removes a temporary VLAN it created after checking its parent, interface index, flags and address count. The boot VLAN 600 must already exist.

When the provider's DHCP server starts late, `run` stops after one unsuccessful cycle. In `watch` mode, the same BusyBox client waits 15 seconds between cycles of up to four discovery packets, spaced three seconds apart. Retries stay on the authorized service while O5 remains valid. A local conflict, a malformed offer or a stopped DHCP process ends the session.

On withdrawal, `run` clears the lease and exits. `watch` stops the old DHCP client, removes its address and route, restores the resolver and closes a tagged interface. It waits for a strictly newer generation on the same interfaces, keeping the lock. The VLAN worker retains the selected learned interface by VID and interface index until the supervisor exits. A change to another service stops automatic selection. Press Ctrl+C or send `SIGTERM` to stop a foreground client, including while waiting.

The [candidate driver](gpon/onu-ipoe.patch) exposes `/sys/class/net/pon0/onu_handoffs` as a read-only snapshot. After `handoffs=v1 generation=N`, each entry contains `VID:ifindex:up:carrier:ipv4_count:stale`. The first entry uses 0 for an authorized untagged service. Tagged entries follow in ascending order. Index 0 means the interface is absent. An inactive grant returns `handoffs=unavailable`. The existing `onu_wan` diagnostic still reports only VLAN 600.

The supervisor checks the grant around the WAN reading and during lease installation. It validates the address, subnet, gateway, lease duration and DNS servers from BusyBox `udhcpc`. An existing default route or populated resolver blocks startup and recovery. The candidate disables IP forwarding and applies the [management subnet filter](gpon/onu-management.patch). It provides no NAT or internet sharing for LAN or Wi-Fi clients.

Before publishing the DNS settings, at renewal and while the lease is active, the MIPS [lease checker](gpon/uf-lease.c) checks the interface index, assigned IPv4 address and prefix. It asks the kernel which route would reach the gateway and each installed resolver, repeating the lookups in reverse order without forcing the source address or interface. The gateway and local resolvers must be directly reachable. Remote resolvers must use the leased gateway. A more specific route can break these checks even if the default route and resolver file are unchanged. The supervisor separately checks the default route, metric, lease expiry and resolver contents.

The authenticated page reads a temporary `/tmp/uf-ipoe/state` record. It only reports a configured lease when the generation, VID, interface index, carrier and IPv4 count agree with the live driver. These local route checks send no traffic. Establishing public internet access requires an independent end-to-end test.

After building the candidate, install `dnsmasq`, `ethtool` and `unshare` in addition to the MIPS test tools. Run as an ordinary user.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash scripts/test.sh --candidate --ipoe
```

The [test](test_ipoe.py) starts two isolated Linux networks inside Bubblewrap. The extra administrative capability in the private user namespace allows the second network namespace. Each network starts with only loopback. A virtual Ethernet pair carries untagged traffic or VLAN 303, 4083 or 600 to a local DHCP, DNS and HTTP server. The harness supplies synthetic driver attributes and reads the actual link and address state. It checks the kernel route, resolves a test name with the MIPS client and retrieves a page from a reserved test address. No packets go to a public resolver or website.

Allow several minutes for the VLAN 600 tests. The test pauses the provider before the first lease and again during a two-minute lease, keeping the GPON grant unchanged. It checks that the old address, route and DNS settings disappear before access resumes. Separate trials change the route to a resolver, withdraw the grant or replace it directly. The test also checks that old grants, late DHCP callbacks and a competing supervisor cannot restart the old session.

To exercise the kernel driver, build the candidate and install the [virtual kernel test dependencies](#optional-virtual-kernel-test). Run this separate test from the repository root.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" python3 -B openwrt/gpon/test_vm.py --ipoe
```

The [diskless guest](gpon/vm/guest_ipoe.h) runs the packaged `uf-ipoe` unchanged on a temporary RAM filesystem. The MIPS shell and DHCP client use the guest driver's live sysfs readings. Native guest `ip` configures the network. The packaged MIPS `uf-lease` checks the resulting routes via netlink. On slower hosts, add `--native-tools` to `--ipoe` to use native text and file utilities in the guest. The shell, `udhcpc`, `uf-lease`, grant checks, packet checks and deadlines stay the same. The guest first checks that the client refuses an idle service. Only the client configures the WAN. An isolated peer serves DHCP and DNS. The test sends UDP in both directions and opens a TCP connection to the address returned by DNS, outside the local subnet.

The guest starts `await untagged` before provisioning. It checks the pending state, a silent DHCP peer, the original resolver and the absence of routes to the gateway and DNS server. After authorization, the guest checks DHCP, DNS, TCP and cleanup on untagged `pon0` and a newly created `pon0.303` while VLAN 600 stays down. On VLAN 600 the guest tests `run` through signal loss, supply loss and a switch isolation fault. It tests `watch auto` through a watchdog timeout. Each withdrawal must stop traffic, remove the address and default route, restore the resolver and preserve the management route. The host compares packet counts from both Linux interfaces with TX descriptor completions and accepted RX frames.

After the watchdog timeout, the guest holds the upstream peer's test VLAN down while measuring stale frame rejection on the shared RX ring. It checks that the peer's transmitted packet count does not change in this interval. The ONU supervisor keeps running independently. After the peer reopens, the same supervisor must obtain a different IPv4 address and DNS server on a newer grant. The guest checks DNS and two-way TCP traffic over the new route, sends `SIGTERM` and verifies cleanup. Candidate runs cannot use the recorded image's capture, replay or export options.

### RAM router

Use this profile only for isolated tests. **Keep the fiber disconnected. The router image exceeds the 4 MiB kernel bank. Never flash it.** Its distinct name, header and directory keep it separate from both the recorded build and the ONU-only candidate. The standard transfer and image checks retain their 4 MiB limit.

From the repository root, use the candidate build prerequisites, the `patch` command and a host with nftables, bridge, VLAN, connection tracking and IPv4 masquerade support. The isolated network test uses Bubblewrap, iproute2, ethtool, dnsmasq, nft, unshare, nsenter and a static MIPS emulator. The last command needs `qemu-system-mips` and builds a separate minimal Malta kernel from the pinned Linux archive. Omit `--download` when the source archives are already cached.

```sh
bash openwrt/build.sh --router --download
python3 -B openwrt/router.py
bash openwrt/build.sh --router --recheck
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash scripts/test.sh --router
UF_QEMU_SYSTEM_MIPS="$(command -v qemu-system-mips)" bash scripts/test-router-vm.sh
```

The local outputs are `work/uf-wifi-build/router/UF-WIFI-ROUTER-RAM.uImage`, `UF-WIFI.dtb` and `SHA256SUMS`. The [router checker](router.py) verifies the MIPS image, kernel configuration, RAM placement, device tree, nftables libraries, scripts and boot policy. No network interface on the physical UF-WIFI is needed.

On this profile the radio and WAN start disabled. The **Internet na ONU** button **Iniciar DHCP e compartilhar** and the foreground `uf-ipoe` command both request sharing. A valid O5 service and a checked DHCPv4 lease on the ONU are required. The lab uses `watch auto` with a single simulated service. No provider VLAN is assumed.

The [router supervisor](gpon/uf-router) keeps global IP forwarding off. It installs an IPv4 nftables table, enables forwarding only on `br-lan` and the selected PON interface, and masquerades client traffic from `192.168.58.100` through `192.168.58.149`. The return path requires tracked NAT traffic. The AP uses the LAN bridge. The PON remains outside that bridge. The address filter does not authenticate individual clients.

The LAN DHCP server advertises `192.168.58.1` as the gateway and up to two upstream DNS servers during sharing. Stopping DHCP, losing the grant or withdrawing the lease restores management-only offers. LAN leases last two minutes. Renew client DHCP after a change to apply the new options immediately. The ONU does not run a DNS proxy.

The firewall permission expires within ten seconds without a refresh from the supervisor. If the process is killed abruptly, stale leases, DHCP options, the lock and inactive rules may remain in RAM. Restart the disposable test environment before another session. Use the panel's stop action or `SIGTERM` for normal cleanup. See [test results and limitations](../docs/bench/RESULTS.md#ram-router).

### Optional MIPS emulation

After building the image, install Bubblewrap and a static big-endian MIPS user-mode emulator on a Linux host with unprivileged user namespaces. Run as an ordinary user. If the emulator is outside the search path, set `UF_QEMU_MIPS` to its absolute path.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash scripts/test.sh --mips
```

The suite runs in a separate user and network namespace. The guest sees UID 0 for local ubus access and temporary directories for runtime files. The tests use the verified image's BusyBox shell, UCI, jsonfilter, ucode, ubus daemon and client. The [GPON tests](gpon/test_mips.py) use synthetic driver files and a private Unix socket. The [Wi-Fi and Ethernet tests](test_wifi.py) simulate radio, bridge, netifd and link responses. This checks userspace behavior without booting the kernel or transmitting frames.

To exercise Linux bridge address changes, packet forwarding and DHCP, install iproute2 with `/usr/bin/ip`, `awk` and a host-native `dnsmasq`. Use the same unprivileged account.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash scripts/test.sh --bridge
```

The [bridge test](test_bridge.py) checks that only loopback exists in a separate network namespace before creating a temporary bridge. The image's MIPS BusyBox changes its MAC twice and restores the initial address. The host's `ip` tool runs inside that namespace to verify each result. The test uses simulated board paths and carrier readings. It has no access to the PC's network interfaces.

Bubblewrap grants NET_ADMIN, NET_RAW and NET_BIND_SERVICE inside the private namespace for this test. Four virtual LAN ports and one virtual AP bridge port exchange frames with 1,500-byte payloads. Each port goes down and returns. The test waits for forwarding, relearns each source and checks 24 unicast frames per directed pair (64, 512 and 1,514 bytes). All 20 pairs must deliver in order without additional copies on other ports or PON. The host daemon uses the lease policy extracted from the image's [init script](luci/init). The test checks five distinct DHCP leases, address retention after recovery, absence of router and DNS options and separation from a sixth PON link. It does not use a radio or test Wi-Fi association.

The concurrent bridge test runs before the outages, with each port down in turn, and after all recoveries. One sender per active peer exchanges 48 frames per directed path. It checks ordering and contents per path, listens for stray copies on all sockets and compares both ends of each active veth with Linux packet, byte, error and drop counters. Each run delivers 4,800 test frames across seven intervals. The reported time includes thread scheduling and receive processing on the host. It cannot measure the board's DMA or radio performance.

### Optional virtual kernel test

To export all ten records from one run, choose ten new filenames in an existing directory. The guest checks the service binding and GMAC counters around each of 11 IP tests, verifies DNS reply interfaces and times four withdrawals through the first UDP exchange on the new grant.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" python3 -B openwrt/gpon/test_vm.py --traffic traffic.json --recoveries qemu.zip --queues queues.json --gmac gmac.txt --scheduler scheduler.txt --endpoints endpoints.txt --omci omci.csv --descriptors descriptors.json --signal signal.json --gem gem.json
python3 -B openwrt/gpon/omci_history.py omci.csv
python3 -B openwrt/gpon/gem_history.py gem.json --trafego traffic.json --serie-qemu qemu.zip
python3 -B openwrt/gpon/tcp_history.py endpoints.txt --trafego traffic.json --serie-qemu qemu.zip --csv
python3 -B openwrt/offline.py --descritores-omci descriptors.json --json
python3 -B scripts/check_backlog.py --pontas-qemu endpoints.txt traffic.json qemu.zip
python3 -B openwrt/offline.py --trafego traffic.json --serie-qemu qemu.zip --json
python3 -B openwrt/offline.py --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --filas queues.json --json
```

To preserve a local run, add `--capture work/my-run` to the `test_vm.py` command above. The parent directory must exist. The test creates a new private subdirectory and keeps `host.log` and `console.log` there, even when the run fails. Recheck that pair with `python3 -B openwrt/gpon/test_vm.py --replay work/my-run/host.log work/my-run/console.log` and new export paths. A second capture using that directory will fail without replacing either file. Keep these logs local. The ten compact exports omit the console. On close the host records the byte count and SHA-256 of the raw console. Replaying a new capture checks both before any exports. Earlier headers still use their original checks. A digest detects an accidental substitution while the host record stays intact. It cannot authenticate the source of both files. Older runs without the LOS event block still support their original exports.

To check existing files in place, add `--verify-exports` to `--replay` and supply one or more of the original export options. This compares only the selected files, byte for byte. A mismatch, missing file, duplicate path or symlink fails the check. For example, to compare the GMAC and scheduler records from a single run, use the following command.

```sh
python3 -B openwrt/gpon/test_vm.py --replay work/my-run/host.log work/my-run/console.log \
    --verify-exports --gmac gmac.txt --scheduler scheduler.txt
```

Use `python3 -B openwrt/gpon/signal_history.py signal.json --trafego traffic.json --serie-qemu qemu.zip` to match the 13 LOS events to the same run. Add `--console work/my-run/console.log` to verify the individual event records as well. The [offline comparison guide](../docs/bench/PREPARATION.md) includes a separate pair of fictional optical time series.

The [OMCI matrix](gpon/omci_history.py) covers a fresh O5 after the last data service is retired. Its CSV contains metadata for 42 requests and their 42 identical retries. Use `python3 -B openwrt/gpon/omci_history.py omci.csv
python3 -B openwrt/gpon/gem_history.py gem.json --trafego traffic.json --serie-qemu qemu.zip
python3 -B openwrt/gpon/tcp_history.py endpoints.txt --trafego traffic.json --serie-qemu qemu.zip --csv --console work/my-run/console.log` to compare the matrix and its timings with that capture. The guest checks the synthetic inventory locally and omits attribute values and frame contents. The current replay requires the `mib=v2` record. Earlier consoles lack the full inventory checks.

The [descriptor observer](gpon/vm/guest_descriptors.h) records the GMAC control words before and after each ownership change for those same requests. The [decoder](gpon/descriptor_history.py) checks all 168 descriptors against the queue selection, ordered MIB steps, message lengths and ring positions before writing a file. A capture with `mib=v2` from before the observer was added can still reproduce its seven original outputs. Requesting `--descriptors` requires the extra observations.

Without `--capture`, the host record and console live in the temporary test directory. Normal cleanup removes both. If an interruption leaves the completed pair there, use the two original paths explicitly with `--replay HOST CONSOLE` and new export filenames. An interruption before the host records the digest leaves the console available for diagnosis only. This option requires the current RAM CRC, the same absolute console path, exactly one completion followed by guest power-down, and all the normal checks. It rejects partial runs. Both input files must be local files up to 64 KiB each. Private logs stay on the test PC. This check establishes consistency of a local run only.

The [endpoint export](gpon/endpoint_history.py) includes 44 Linux interface readings, the RAM CRC and a digest of the traffic JSON. Version 2 adds 14 route checks paired with the DNS records, four withdrawals and five pairs of rejected management routes. Version 3 also ties four shared RX checkpoints to the same run’s recovery archive. Version 4 adds 12 LAN application observations with monotonic times outside the PON traffic windows. Version 5 adds TCP counters for each of the 11 rounds. Version 6 also requires a management filter summary and a verified HTTPS response after every LAN exchange. Each run includes the counters for both base devices, `pon0` and `ufwan0`, before and after the IP exchange. The guest reads each pair twice around the DMA snapshot and keeps the same binding. It allows up to ten attempts to get stable counters at each boundary. A new error or drop, a counter regression or a disagreement with DMA invalidates the run. Prior drops outside the window are preserved. These counts include protocol traffic and cannot be substituted for application goodput. Older JSON and ZIP exports remain readable by the offline checker. Replaying a console through the current guest tests requires the route and shared RX observations as well. The offline reader still distinguishes v1 without route results and v2 without the late RX checkpoints.

The standalone [uf-route](gpon/uf-route.c) is built in `work/uf-wifi-build/` for MIPS. It stays outside the RAM image. The [reader](gpon/uf_ipv4_route.h) asks Linux to resolve the data peer and resolver using destination-only IPv4 lookups in both orders. It requires the expected interface, preferred source and next hop on the main routing table. An absent path requires a matching kernel reply with `ENETUNREACH` on every lookup. The program sends no application data, makes no name resolution request and installs no routes. The fixture supplies the DNS exchanges independently. See [preparation](../docs/bench/PREPARATION.md) for the supported network profile and interpretation.

The [scheduler export](gpon/scheduler_history.py) records the active generation, successful installations and restored reservations at four points. The final counters include upstream commands that reached the device before an error. Replaying a console requires each checkpoint between the matching service events and the shutdown summary between the GPIO and GMAC counters. The guest checks the kernel warning flag after module removal. For Linux 7.3 and newer, the [guest compatibility header](gpon/vm/guest_workqueue.h) selects the per-CPU queue for the watchdog in the guest transport object. The pinned MIPS kernel is built without this header. Files produced by earlier runs remain separate.

The [GMAC export](gpon/gmac_history.py) uses v5 for new runs. The first line after the CRC header records two successful GMAC IRQ registrations, one rejected foreign action and eleven rejected operations with the stale binding. The eight remaining rows preserve the v4 layout, including RX2 operations, I²C, storage, ownership, admission, IRQ, fence and ring counts. The host verifies the separate `omcctx` and `rxclean` records before publishing files. The `rxclean=v2` console record covers initial allocation failures, storage changes between claims, reuse and calls into the data scheduler with an obsolete IRQ registration. The original `rxclean=v1` captures remain replayable with their own headers. New private capture headers list the required evidence so a missing block cannot silently produce a legacy export during replay. The backlog checker also reads the earlier v1 through v4 artifacts. No DMA addresses, frame contents or identity values are exported.

The [traffic fixture](gpon/vm/guest_path.h) queues both directions before draining either peer and checks each byte against a run and direction marker. The JSON and ZIP files omit the full console. The traffic JSON stores the SHA-256 of the paired archive. The queue JSON includes the virtual request and six independent device readings for the first captured service. Scheduling under emulation and setup delays affect every timing. See the [measurement guide](../docs/bench/BENCH-GUIDE.md#traffic-and-recovery-on-qemu) for units and limits.

The [driver test](gpon/test_vm.py) compiles the native ONU code with a synthetic switch into a temporary x86-64 guest module. It boots a diskless QEMU guest without a NIC, runs the image's MIPS BusyBox and console editor, and checks the kernel interface through sysfs and `ip link`. Only the guest loads the module. The test checks the controls and teardown without emulating the physical RTL9607C.

The [virtual optical bus](gpon/vm/guest_status_bus.h) deliberately requests a second client at the same address twice. The guest kernel may report two address collisions with error `-16`. The first client must stay registered. The test releases the last client before unloading the module, which also provides the adapter. A current console must include one `statusbus` result between the shutdown check and `rxstorage`. The physical masters remain disabled in the RAM image.

The [status reader](gpon/uf_status_read.h) handles transient RTNL contention during address changes. It retries only an initial `read` returning `EBUSY`, up to ten attempts spaced 10 ms apart. Partial records, extra lines, open failures and all other errors stop the read. The [host and MIPS regression](gpon/test_guest_status.c) exercises the retry limit and rejects partial observations. Commands, writes, preflight and loopback operations are never retried.

The [diskless guest](gpon/vm/guest_status.h) uses this reader for a fixed list of ONU status files. In the candidate and router images, `uf-lease status` reads `onu_binding`, `onu_guard`, `onu_handoffs` and `onu_binding` again on `pon0`. It publishes three complete lines only when the two binding records match byte for byte. The supervisor also checks the generation in the handoff list.

Run as an ordinary user with `qemu-system-x86_64`, `qemu-mips-static`, GNU cpio, iproute2, kmod, a C compiler, the OpenSSL development headers and libraries, and a readable x86-64 Linux kernel with matching build headers. It uses `/boot/vmlinuz-$(uname -r)` and `/lib/modules/$(uname -r)/build` by default. Set `UF_GUEST_KERNEL` to another installed kernel release if needed. The guest kernel needs module loading, regmap, the built-in I²C core (`CONFIG_I2C=y`), IRQ simulation (`CONFIG_IRQ_SIM=y`), IPv4, network namespaces, 802.1Q, Linux bridges and dummy Ethernet devices. For modular networking support the builder uses `modprobe --show-depends` to package the dependencies in the guest. The MIPS shell runs the image's VLAN worker. An x86-64 copy of `ip` handles the guest kernel's native-endian VLAN netlink attributes.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" python3 -B openwrt/gpon/test_vm.py
```

Add `--recoveries qemu.zip` to save the four verified v4 records in a new archive. Each JSON member contains the simulated OLT profile, binding and controller counters plus the four VLAN 600 snapshots. The archive omits the console log. The command refuses to replace an existing file. After extracting it, compare a record with `python3 -B openwrt/offline.py --recuperacao <file> --json`. For the complete archive run `python3 -B openwrt/offline.py --serie-qemu qemu.zip`. This checks the four v4 records in order and compares the controller, interface and counter history across recoveries. The current virtual GEM reader supplies matching observations. A record with unknown encryption still exits with status 1.

Expect errors for an unset serial, attempts to open without a usable service, an address conflict and a loopback request during active traffic. The first session checks both explicit grant responses. The second uses another serial, a simulated interrupt and the built-in automatic PLOAM transport. It checks the six-word slot and both ONU-ID registers, rejects explicit grants and exercises 25 failure cases, including loss of the TX inhibit during the serial slot and ONU-ID assignment. A virtual SMBus adapter also tests the RTL8290 status client, bus failures and a changed calibration between attach and start. It verifies Ethernet and VLAN frames through `pon0`, rejects the wrong stream and blocks TX after a simulated service expires.

The [shared RX fixture](gpon/vm/guest_ingress.h) submits the guest peer's Ethernet traffic through a separate NAPI poller and 64 simulated in-band descriptors. It leaves one slot empty during a change of grant with an unchanged SID and VLAN. The other positions include a copper frame and two descriptors with corrupt address or end marker. The device completes the empty slot under the new grant. The host checks for 60 stale PON frames during the ring test and two fresh deliveries including one after wrap. Each of four outages has one inactive probe, one frame built while the old generation was active and completed after withdrawal, and two copper frames. The guest queues the late frame and the second copper frame while the poller is paused. After reactivation the poller must discard the old PON frame and pass the copper frame to the normal Ethernet path. This brings the stale count to 64. It measures handoff to the guest stack, without a physical switch or LAN peer. Additional packet tests exercise a lower-device injection, a management trap, a missing CPU destination, a reserve buffer and an oversized native frame.

The [data TX fixture](gpon/vm/guest_data.h) fills seven Ethernet slots, completes a management reply behind them and reuses SID 87 and VLAN 600 with an old TX still pending. It checks the retry limit and a successful replacement, a failed TX command, an altered DMA address and two deadline failures. One deadline expires behind a copper frame during service verification, the other before reclaim. The host checks five `uf-gpon data` snapshots including the initial association and final detach.

The [DMA fixture](gpon/vm/guest_dma.h) exercises the Linux buffer mapping and descriptor code used by the MIPS GMAC driver. It simulates RX metadata and TX completion on a guest root device. Look for `Guest verified mixed Ethernet and OMCI DMA mapping` and `Guest verified OMCI DMA RX budget`. The latter covers the dedicated management ring and a service change with a pending request.

The [lane fixture](gpon/vm/guest_lane.h) verifies supply feedback and the guarded reset sequence on a synthetic register bus. Look for `Guest verified IRQ preflight shutdown` after the test blocks reattachment following an uncertain power-off. The guest also checks CPU–PON isolation, RX publication and retirement, counter wrap and loss of progress, LOS, LOF and LOM.

A second simulated Linux IRQ drives the GMAC management poller. Look for `Guest verified simultaneous GMAC and LAN IRQs` after checks for unrelated traffic, a shared interrupt, a completion at unmask with and without a latch, five source faults and NAPI saturation. Only Ethernet has a physical interrupt binding on this board.

The test inventory enables [extended OMCI](gpon/README.md#extended-messages-and-recovery). Look for `Guest verified extended OMCI over DMA` after a 1,980-byte request, a retry and a damaged frame. The `Guest verified bounded reservation retries` check covers recovery, exhaustion and withdrawal during backoff. The `Guest verified GMAC RX preparation` check includes a read of the same service attribute that LuCI uses, before and after detach.

The `Guest verified GMAC TX stop and wake` check covers the shared TX port. The guest simulates a failed TX poll command after descriptor publication, checks late completion and then brings the conduit down. The MIPS build checks the controller and GMAC objects for the corresponding calls and definitions.

Two independent Linux IP stacks exchange UDP and TCP payloads over `pon0`, `pon0.600` and the learned `pon0.303`. The test also checks the VLAN worker before and after replacing the service. Look for `Guest pon0.600 IP passed` eight times, `Guest pon0.303 IP passed`, `Guest verified VLAN learning` and `UF_ONU_VM_OK`. The third and fourth VLAN 600 runs surround an O5 signal loss and a new activation. The guest reuses OMCI transaction IDs, provisions the service again and rejects a late TX completion, an old RX request and a stale stream offer. Look for `Guest verified O5 recovery after LOS`. The fifth run requires a new generation after an illegal change to the encryption observation, a wrong RX decoder at publication and a changed TX GEM on refresh. The sixth verifies a new session after losing independent supply confirmation during O5 with outstanding DMA. The seventh follows a failed isolation audit and a fresh grant. Its supervision deadline expires with data and management DMA pending. The eighth tests a fresh grant after that outage. A final GEM readback fault exercises watchdog shutdown. The host checks eight `uf-gpon binding` captures against the provisioned service and verifies matching clear-service observations on all recovered grants. The guest has no external network connection.

The [DHCP fixture](gpon/vm/guest_dhcp.h) runs the verified image's MIPS BusyBox `udhcpc` on `pon0.600`. The peer in another guest namespace serves a different IPv4 address in each of eight rounds. It checks the transaction ID, client MAC, selected server and requested address. A guest-only callback passes the lease to the native test, which configures the address and a temporary route through the advertised gateway to the advertised DNS resolver. For the four forced failures the route stays installed until the VLAN closes. A new socket must lose the route even while the previous IPv4 address remains. The fixture deletes just its own address and checks the interface again. Look for `Verified eight MIPS DHCP leases`. The board configuration leaves the WAN disabled.

The [lease timer test](gpon/vm/guest_lease_timer.h) also keeps a client alive within the first grant. It checks the first unicast renewal and a replacement DNS resolver. The server then stops responding until the advertised 32-second lease has elapsed. The guest validates unicast and broadcast retries and checks the client's deconfiguration event separately from the nominal expiry. The guest removes its test route and address at deconfiguration and checks again for an empty, connected VLAN at expiry. The same client acquires a new address, checks DNS and explicitly releases it. This adds roughly a minute to the test.

The next OMCI service change leaves two test IPv4 addresses on VLAN 600. Both remain after the driver closes the interface. Reopening must fail twice, first with both addresses and then with one still present. Removing the last one lets the guest configure a new static address before opening the interface. The guest separately checks native traffic and VIDs 0, 202, 303 and 4083, an unrelated peer using VID 303 and the replacement of a blocked device. Look for `Verified IPv4 block across OMCI replacement`.

The [VLAN fixture](gpon/vm/guest_vlan.h) models the 4,096 hardware words separately from the LAN view. It checks port settings, all 20 table accesses in a four-row installation, a write with no effect, a lost completion and a row that changed owners. The MIPS build checks that the DSA sync path consults the active PON grant. The guest exercises the common transaction code on an in-memory bus. Only the compiled MIPS adapter calls the switch table API.

The guest compares a regular bridge port with the PON parent and a customer VLAN. It attempts reserved, provider and stacked VLAN links before granting service. The IP tests leave TCP and UDP sockets open while the guest injects four separate failures involving signal, supply feedback, switch isolation and supervision expiry. Each case checks that the VLAN goes down, UDP forwarding stops in both directions and a new socket has no route to the peer. The application closes both failed TCP sockets with zero linger after each forced loss to avoid a pending FIN on a later service. Later openings test fresh traffic on the same VID and TCP ports without address reuse. The MIPS suite also runs the VLAN worker tests with the image's BusyBox shell.

The guest fills the OMCI queue, leaves a full RX ring behind it and completes a request out of order across a second provisioning change. Two more requests arrive without a delivered interrupt. The periodic watchdog recovers both without acknowledging the LAN event. The host checks four snapshots from `uf-gpon dma` across activation, faults and detach. Look for `Verified DMA backpressure, nine stale descriptors, two lost IRQs and two RX deadlines.`

The [queue routes](gpon/README.md#authorized-queue-routes) bind OMCI queue references, stream assignments and the complete VLAN policy as a unit. To check the [synthetic example](gpon/exemplo-filas.json) against an OLT record and a single ONU snapshot, use `python3 -B openwrt/offline.py --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --filas openwrt/gpon/exemplo-filas.json`. Add `--wan openwrt/gpon/exemplo-wan.txt` to include IPv4. The v3 queue trace includes two engine idle indicators in addition to both gates. A busy direction blocks programming, publication and release while gated. A v2 trace can still establish the order and gate states but cannot confirm that earlier work has drained.

The [management grant tests](gpon/vm/guest_activation.h) use separate O5 sessions to inject 25 faults at two points in Configure_Port-ID. They require zero ACKs before enqueue and exactly one if the fault lands after enqueue. In both cases the gate must stay closed. Another session expires after word three. Fifteen sessions cover faults at gate opening and eleven exercise live failures, including a disagreement between the management reply count and shared TX occupancy. Four further sessions change the RX base, count, stride or shift during processing of a Set request. Two fail before the MIB changes and two after the change but before reply submission. All four suppress the reply and stop the channel. The 87 automatic O5 entries include these 81 failure trials. Six failures occur after RX opens but before TX admission completes. Four more exercise upstream feedback and shutdown during service. Two keep the claim until independent idle observations resolve the stop. The [DMA test](gpon/vm/guest_dma.h) also flips each of 159 bits after publication on separate management and data descriptors. It checks OWN before every return and checks an unmodified descriptor for each path. The controller now requires the owner to read the actual management admission, interrupt mask and engine idle state separately from the commands. The O5 count alone does not establish a working OMCC or an Ethernet service.

After building, run `UF_QEMU_MIPS="$PWD/work/emulation/usr/bin/qemu-mips-static" python3 -B openwrt/gpon/test_shared.py` from the repository root. The [register test](gpon/test_shared.c) compiles the GMAC reader from the MIPS build and the shared-ring check for both the host and MIPS. It substitutes a register array for the bus. The same command runs [queue selection](gpon/test_core.c), [service teardown](gpon/test_release.c), [RX retirement](gpon/test_omcc_ring.c) and [TX completion checks](gpon/test_omcc_tx.c) on both architectures. The TX tests compile the pending-reply and descriptor checks from the driver, with a CPU-only model for socket-buffer length. The teardown harness uses the MIPS build source with memory-only callbacks to check that failed stop confirmation retains the CAM and VLAN entries. The RAM image provides `uf-gpon gmac` for a read-only comparison with the running driver.

The activation tests inject elapsed deadlines during serial staging, while awaiting the next OLT message and around MAC updates. They check the switch and GTC masks, withhold three GPON interrupts through automatic O5 entry and deliver the delayed interrupts after watchdog processing. The host checks four `uf-gpon gtc` snapshots and the guest verifies that only one FIFO dequeue occurred at each step.

Before activating management receive, the [guest](gpon/vm/fixture.c) tests 192 shared register failures across the three checks leading up to NAPI attachment. Eleven additional cases inject a pending interrupt, a read error, a non-boolean pending value or early descriptor completion. The guest also delivers a simultaneous Ethernet interrupt with management pending at each of the three checks. Only the Ethernet source may be acknowledged. No board interrupt is used.

The [startup fault matrix](gpon/vm/fixture.c) corrupts or omits individual GMAC readings and injects both negative and unexpected positive return codes. It covers all eight fields in both passes at three stages, for 192 startup refusals before O2. Seven separate cases check that a changed management RX ring, occupied RX ring or poller, and stale data or management TX bindings and transfers prevent reset without reclaiming those resources. During each of the four live outages the [virtual supply](gpon/vm/guest_lane.h) must see admission closed, the management IRQ masked and the poller still attached at cutoff. This checks ordering in the driver. The actual cutoff latency and electrical interlock still require measurement.

Three invalid timing settings stop attachment before any power request. Four injected faults exercise the final inhibit check before power, loss of supply feedback, startup expiry and loss of inhibition before profile staging. The [host and MIPS supply tests](gpon/test_supply.c) use a deterministic clock for 28 settling scenarios and 28 shutdown scenarios per architecture. The [protection trace](gpon/exemplo-protecao.json) uses independent synthetic times to exercise the offline comparison. Its seven trials record both power-off readings and separate reaction time from the controller's shutdown interval.

The optional [lane adapter](gpon/rtl9607c_lane.c) rechecks the controller's supply and inhibit feedback during the simulated reset. It requires fresh observations and bounds every phase by the original startup deadline. The [guest](gpon/vm/guest_lane.h) must reject seven faults after each of the three writes and at the final sample, plus a completed reset outside O2. The passive RAM kernel excludes both the adapter and the writer. Electrical lock sensing, exclusive physical lane ownership and board timing still need qualification.

The optional [receiver check](gpon/rtl9607c_receiver.c) compares the board's independent reference, lock, signal, module alarm and inhibit feedback with two samples of the lane, MAC, raw signal fields and burst settings. The [guest](gpon/vm/guest_activation.h) verifies that qualification leaves interrupt history intact. A separate test injects each transient LOS, LOF and LOM with and without IRQ delivery. The dispatcher must preserve the simultaneous LAN latch in all six cases. Both local suites exercise the [receiver](gpon/test_receiver.c) and [reset](gpon/test_lane.c) using RAM inputs, without a kernel build.

The [optional calibration adapter](gpon/rtl8290_calibration.h) binds a qualified volatile layout to the status client's target before attaching the controller. The [guest](gpon/vm/guest_calibration.h) uses a synthetic mapping with eight spans. It checks all 640 bytes and the untouched portions of the four windows, including after the lane reset. The final `calmap=v1` record confirms 14 injected faults and cleanup after shutdown. A new run requires this record. Historical captures from before that check can still reproduce their earlier outputs. See the [owner contract](gpon/README.md#optional-volatile-calibration-adapter) for the scope and remaining board requirements.

The guest also drives the delayed worker before an IRQ exists. It checks expiration during profile transfer, while waiting for a start and on the start path itself. The 24 post-reset fault cases include four optical banks, eight SMBus errors, isolation, timeout, loss of TX inhibition, five port settings, a foreign membership in row 4095, an indirect read error, expiry halfway through the VLAN table and IRQ polarity drift. Two O2 checks expire the session deadline before and during a supervision pass. In O5 the guest holds RTNL and verifies rejection of new data and OMCC requests before the worker can run. The host checks the fault log from `uf-gpon guard` through O2, O5, recovery and a final failed shutdown. Look for `Verified first fault, phase, trip counts and persistent restart block.` The restart block lasts for the lifetime of this controller.

For each simulated failure the guest records the binding, protection state, GTC events and both management and data DMA counters before, during and after withdrawal. The host checks all four sequences with the [offline comparison](offline.py). The v4 record links each outage to its preceding DHCP grant and the next one. It checks the same VLAN interface while active, withdrawn, paused after cleanup and active again. In both v3 and v4 a revoked data descriptor remains outstanding during each simulated fault. The host checks that the descriptor was discarded before new traffic. A probe during each outage must increment the inactive counter, and accepted RX frames must stay constant between the outage and the quiet post-activation sample. The checker still accepts v2 without data RX counters and v1 without either data counter group. Each active capture must agree with a separate synthetic GEM observation. The guest exercises 15 readback failures at each of four points, missing reader behavior and a live state change. Its [optional reader](gpon/rtl9607c_gem.h) checks a pair of independent, timed observations against the reserved queues and the direct RX and TX associations. The guest also tests 38 faults on a published route. The passive image has no board source for this indication.

The guest moves a separate Ethernet peer, `uflan0`, into a fresh network namespace for each LAN test. It sends UDP payloads to `ufpeer0` through the shared receive ring. The reverse path uses a simulated Ethernet link in the [guest module](gpon/vm/fixture.c). Each application checks the contents and sizes of eight datagrams in each direction, alternating 64 and 1,472 bytes. The guest checks for queued duplicates and requires unchanged PON ingress counters and binding. It runs this sequence before each fault, during withdrawal and after recovery. These are discrete application samples. They do not cover continuous availability, the switch's physical ports or the hardware transmit engine.

The [IP test](gpon/vm/ip.c) checks both sides of the IPv4 MTU boundary with fragmentation disabled. It adds a temporary host route, resolves a synthetic DNS question through the peer, removes the route and checks management isolation. Each run also echoes 32 marked UDP datagrams of 1,024 bytes and times the delivery of 32,768 TCP payload bytes in each direction. The host checks the path order, counts, RTT percentiles and transfer times. The measurements reflect guest scheduling and two virtual network stacks. They cannot establish physical link performance. The packet tests validate VLAN admission on both RX and TX, including rejection of stacked tags.

The v5 endpoint export adds three TCP_INFO snapshots per socket, represented as two sets of deltas on each path. [TCP accounting](gpon/tcp_history.py) checks the unique bytes sent, acknowledged and received, the retransmissions and the data and control segment counts from both ends. It matches the times to the application loads and the interface totals to DMA. The CSV contains 44 rows with the generation, phase and direction. Use the [archived example](TCP-MEDICOES-21d1b9a1.csv) to check units. The guest has a 1500-byte IPv4 MTU and compares segment counts on a path without aggregation. Earlier endpoint exports remain readable with `--pontas-qemu`.

The [optional driver patch](gpon/onu-management.patch) filters outer IPv4 and Ethernet/IPv4 ARP traffic to and from the dedicated 192.168.58.0/24 management network on the PON service. It assumes a disjoint service subnet. It runs in the test module and the IPoE candidate, and builds in the separate MIPS board object. The recorded RAM image remains unchanged. The guest checks 120 synthetic frames in memory, including non-linear buffers, native frames and both inline and metadata VLAN tags. This test does not address IPv6, tunnels or physical switch isolation.

The guest runs the image's MIPS px5g and uhttpd with an ephemeral test certificate. The [client](gpon/vm/guest_https.h) connects from a separate namespace to 192.168.58.1 over the emulated copper port. It verifies the local certificate and the test name `uf-wifi-ram`, then checks the static LuCI page against the packaged bytes. It uses no CGI, login or external DNS. The pinned px5g emitted a 16-byte address for the original IPv4 SAN. IP identity verification failed and remains an open issue for that image. The v6 timings include namespace setup, UDP and the complete HTTPS check.

## 3. Prepare a bench session

**Keep the fiber disconnected.** Use only a verified board revision, a previously validated UART connection and the original power supply. Do not power the board from the USB serial adapter or handle an exposed board while it is energized. This project does not establish the electrical state of the optical transmitter.

The USB serial adapter must have a stable symlink under `/dev/serial/by-id/` pointing to a `ttyUSB` character device. Set `UF_SERIAL` to the full symlink path of the verified adapter. The loader needs exclusive serial access, `fuser` and the `sb` command from lrzsz. The console uses 115200 baud, 8N1 and no flow control.

For an interactive terminal on Linux, install pySerial and run `python3 scripts/console.py` from the repository root with one CP2102 attached. It uses UTF-8, filters ANSI control sequences and marks decoding failures with `[erro RX]`. Opening the terminal sends no keystrokes. It does not identify the attached board. Exit with Ctrl+] before using a loader or USB helper.

**Use the next command only at the idle `9607C/9603C#` U-Boot prompt.** Close other serial programs first. Do not run this command against a Linux shell.

```sh
python3 -B openwrt/gpon/guarded.py boot-ram
```

The [loader](boot.py) checks the U-Boot version, memory map and autostart setting. It transfers the image with YMODEM, checks the header and RAM CRC, and boots from RAM. A normal restart without interrupting U-Boot returns to the installed firmware. This bench unit uses bank 0 and has no second bootable image. See the [recovery notes](../docs/bench/RECOVERY.md). Do not use this file with sysupgrade or the vendor updater.

## 4. Inspect the running board

For a local check with no host helper, use the board console after booting the RAM image. Leave the fiber disconnected and the radio off.

```sh
uf-check
uf-gpon init-check
uf-gpon test-reset
uf-gpon diagnose
uf-gpon snapshot
```

`uf-gpon init-check` reads the actual lane 0 mode and MAC reset flags. The [startup guide](gpon/README.md#check-the-startup-state) explains how to interpret each reading. The separate `test-reset` command runs controller initialization entirely in memory with synthetic input. The CPU test checks five phase deadlines, three updates without a reported change and six unstable assertion readings. The [shared register reader](gpon/rtl9607c_gpon.h) rejects empty reads and unexpected positive bus status before a snapshot or an assignment can be confirmed. Its success can coincide with `RST_DONE=0` on the physical controller. The [GPON test plan](gpon/README.md#testing-the-reset-writer) includes the optional host check and failure cases.

The GPON summary and JSON snapshot each request a fresh reading. Exit status 2 means the reader could not confirm MAC readiness. The driver withholds downstream fields in that case.

Leave the radio disabled for the guarded diagnostics. Use `status` only after the matching RAM image has booted. These commands operate from the host.

```sh
python3 -B openwrt/gpon/guarded.py status --save
python3 -B openwrt/gpon/features.py --live
```

The status check compares the live device tree, pin ownership and GPIO mask with the expected values before taking three readings. It saves parsed readings under `private/reports/`. Exit status 2 indicates incomplete or unstable GPON readings. See the [field guide](gpon/README.md) for interpretation.

- Add `--init-check` to the status command to check lane 0 mode and compare the reset flags against each sample. The host saves the mode with `--save` and returns status 2 for a non-GPON or unstable mode.
- Add `--ubus load` to the status command once per boot to verify and start the optional service bundled in the RAM image. Use `--ubus check` for later comparisons. The service omits the optional lane mode.
- Add `--ethernet` only with a single direct Ethernet cable to the PC and `UF_NIC` set to that dedicated interface. The test checks the learned port and IPv6 link-local addresses before sending three local pings. It compares both endpoints’ interface indices, carrier transitions and packet, error and drop counters across the interval. The interval includes other local traffic. No addresses, DHCP settings or routes are changed. With `--save`, the report keeps Ethernet counters and the test outcome separately from the optical status, even when the local exchange fails. `python3 -B openwrt/offline.py --portas lan1.json lan2.json lan3.json lan4.json` checks saved reports for distinct ports, matching image, stable link masks and complete local exchanges.
- Omit `--live` from the feature inventory to inspect only the image on the host.

To compare clock settings and transmitter controls without driving the pins, run `python3 -B openwrt/gpon/controls.py --digital --save` on the host. It compares three settings with the arguments found in both factory startup routines. The [clock and transmitter checks](gpon/README.md#clock-and-transmitter-checks) explain how to interpret differences. A successful digital read cannot establish GPON clock lock or optical power.

### GPON serial and MAC

Use the [native ONU driver](gpon/README.md#native-onu-identity) at the OpenWrt board console with the fiber disconnected, Wi-Fi off and terminal logging disabled. It has no stock firmware dependency.

```sh
uf-gpon identity set
uf-gpon identity status
uf-gpon identity test
```

The prompts take the assigned ONU serial first and the `pon0` MAC second. Add `serial` or `mac` after `set` to change just one. Use `uf-gpon identity restore` to return to the boot defaults. Console edits are staged in RAM. On this installed bench unit, save from the PC with `python3 -B openwrt/gpon/native_id.py salvar` or use the [persistent editor](../docs/bench/BENCH-GUIDE.md). The test simulates serial assignment and ranging while the link stays down.

To use the [PC editor](gpon/README.md#edit-from-the-bench-pc) instead, close the terminal on the serial port and run `python3 -B openwrt/gpon/native_id.py set` on the host. The PC verifies the RAM image, board and driver before asking for the two values.

For a [read-only hardware check](gpon/README.md#check-the-controller-and-test-the-serial), run `uf-gpon activation-check`. It shows the lane, reset, clock and burst settings. Expect exit status 2 even after a successful read. This build cannot register or carry traffic on fiber.

### RX and TX in RAM

The [local frame test](gpon/README.md#test-rx-and-tx) requires build `f4bf1f71` or a later build containing `onu_loopback`. The earlier identity image `cd8d87dd` lacks this test. With fiber disconnected and the new image already running, close the serial terminal and run `python3 -B openwrt/gpon/native_id.py rx-tx` from the PC. Leave the serial and MAC unset if you only want to test frame handling. Expect three frames and 3,092 bytes in each direction inside the driver.

### Local identity

After a RAM boot, use the board console with logging and local echo disabled. The [identity editor](uf-id) prompts for each value with echo off. Keep passwords, provider credentials and subscriber identifiers out of these fields.

```sh
uf-id set serial
uf-id set label
uf-id status
```

| Field | What changes | Accepted input |
| --- | --- | --- |
| `serial` | Inventory tag for this session only | 1–40 ASCII letters, digits, periods, underscores or hyphens |
| `label` | Local description of the unit | 1–32 of the same characters, plus internal spaces |
| `lan-mac` | Linux bridge `br-lan`, immediately | Locally administered unicast MAC, six colon-separated hex pairs |
| `ap-mac` | Local Wi-Fi access point on its next start | A separate locally administered unicast MAC |
| `ssid` | Local network name on the next AP start | Same format as `label`. Use a name distinct from the WDS uplink |

The inventory fields leave the factory serial and the ONU identity unchanged. They have no effect on provider registration. The image keeps the profile under `/root/.uf-id` in RAM with owner-only permissions. A reboot discards it. The image verifier rejects any build containing that directory.

Use `uf-id set FIELD` to enter a value and `uf-id clear FIELD` to remove it. Replace `FIELD` with a name from the table. Both `uf-id status` and `uf-check` hide values. Use `uf-id get FIELD` only at a private console to print an override. An active AP advertises its SSID and MAC over the air.

**Stop Wi-Fi with `uf-ap off` before editing any network field.** To change or restore the LAN MAC, start with all four Ethernet ports disconnected. Leave the fiber disconnected. Skip this test if a port is in use. The following commands generate an address, check the result and restore the original address.

```sh
uf-id random lan-mac
uf-id status
uf-id clear lan-mac
```

The editor reads the address back from Linux after each change. Clearing `lan-mac` restores the address saved before the first edit, even after several changes. If another process changed the bridge address, the editor stops.

For a custom access point, run `uf-id set ssid` and optionally `uf-id random ap-mac`. Start either Wi-Fi mode below from the console. The controller checks the SSID and any requested AP MAC during startup. Stopping Wi-Fi keeps these preferences. To return to the defaults, stop Wi-Fi and clear each field you set with `uf-id clear ssid` or `uf-id clear ap-mac`.

## 5. Test Wi-Fi separately

The [radio profile](wifi/wireless) starts disabled and contains no key. It uses Brazil's regulatory domain, 2.4 GHz, HT20 and WPA2-CCMP. Only use the profile where those settings are permitted. Live GPON diagnostics require the radio to remain disabled.

| Board console command | Action |
| --- | --- |
| `uf-check` | Report memory, Ethernet carrier, speed, duplex, packet and error counts, radio checks and Wi-Fi status |
| `phy-status` | Read the four Ethernet PHYs |
| `uf-ap check` | Check the MT7603 identity, calibration data and bridge |
| `uf-ap on` | Start the local AP on channel 1 for a wired uplink |
| `uf-ap repeat` | Start a WDS station and the local AP on the upstream channel |
| `uf-ap status` | Check the AP, bridge membership and any WDS association without printing upstream details |
| `uf-ap off` | Stop both interfaces, remove their generated configuration files and restore the keyless profile |

Use the board console with logging and local echo disabled. Both modes use the same radio and bridge. Run `uf-ap off` before changing modes. The controller keeps the active profile in RAM with owner-only permissions. It attempts to restore the disabled profile on startup errors, timeout or interruption.

### Ethernet uplink

Before any upstream bridge or repeater test, stop the local DHCP and HTTPS services with `/etc/init.d/uf-luci stop` over the UART and check that `pidof dnsmasq` returns no PID. Disconnect the upstream network before rebooting. Then use one LAN cable to an upstream router that provides DHCP, DNS and internet access. Run `uf-ap on` and enter a new passphrase for the local AP. Its default network name is `UFiber-AP`.

The [host helper](activate.py) is optional for wired mode. It uses `uf-ap on --default` and stops before sending the passphrase if you configured a custom SSID or AP MAC. It expects a private, owner-only file at `private/UFiber-AP.txt` containing one line starting with `Wi-Fi password`, two spaces and a 12–63 character key made of ASCII letters, digits, underscores or hyphens. Keep this file private. You can use the board prompt instead to avoid saving the key.

### Experimental WDS uplink

Use an isolated test access point you control. It must accept four-address stations, use WPA2-PSK with CCMP and share a fixed channel and compatible beacon interval with the UF-WIFI. Ordinary Wi-Fi client support alone is insufficient. The upstream router provides DHCP.

**Keep every LAN port disconnected throughout this test.** The bridge has no spanning tree protection. The controller checks all four carriers during startup and on request with `uf-ap status`. It does not monitor cables continuously after startup.

Run `uf-ap repeat` on the board and enter these four values when prompted. Never put passphrases in a command line, report or issue.

| Prompt | Accepted input |
| --- | --- |
| Upstream network | 1–32 ASCII letters, digits, periods, underscores, hyphens or internal spaces. Choose a name different from the local AP |
| Channel | Fixed 2.4 GHz channel from 1 to 11 |
| Upstream WPA2 passphrase | 8–63 ASCII letters, digits, spaces or characters from `._-!@#%+=` |
| New local AP passphrase | 12–63 ASCII letters, digits, underscores or hyphens. Use a different key |

The controller allows up to 40 polls for the AP and station. It checks the selected network, channel, association, WPA2-CCMP, four-address mode and membership of both interfaces in `br-lan`. A successful status only confirms the local link.

To check forwarding, join the local AP from a separate test client with cellular data disabled. Confirm it receives a lease from the upstream router, reaches that router and resolves a hostname. Test internet access only if the isolated network provides it. If the station associates but the client receives no lease, check WDS support at the upstream AP. Run `uf-ap off` and confirm `uf-ap status` reports Wi-Fi disabled when finished.

Read the [bench report](../docs/bench/RESULTS.md) before interpreting a link, visible SSID or driver response as a successful connectivity test.
