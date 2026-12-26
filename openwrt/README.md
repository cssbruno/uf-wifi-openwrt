# Build and run the UF-WIFI RAM image

The only target is the Ubiquiti UF-WIFI rev. 1.0 with an RTL9607C rev. A and 256 MiB of RAM. The build uses the [board device tree](uf-wifi.dts), [kernel configuration](kernel.config) and generic and Realtek patches from [OpenWrt commit 571bfe7](https://github.com/openwrt/openwrt/tree/571bfe73483f99db2f062eea13222155ab0ee35c). The [initramfs builder](ramfs.py) selects big-endian MIPS userspace programs from the OpenWrt 25.12.6 Malta archive. It excludes the Malta kernel and kernel modules. The images with internet access use [programs built from source](#programs-built-from-source) instead.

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
python3 -B openwrt/offline.py --compare openwrt/examples/service.json
python3 -B openwrt/gpon/guarded.py verify
bash tests/run.sh --full
bash openwrt/build.sh --recheck
```

- `--download` fetches missing archives. After the first build, omit it to reuse cached sources without downloading anything.
- The [offline checker](offline.py) validates the image independently of USB devices. Omit `--compare` for image checks alone. The example contains synthetic service records. With `--json`, the result includes an explicit `physical_trial: false` field.
- `--full` includes the image, device tree, serial transfer and radio tests. Run `bash tests/run.sh` alone for the source-only suite.
- `--full` also runs [768 connections](../tests/image/test_flows.py) through the rules of the router on this computer's kernel, in private networks. It needs nft, iproute2 and unshare. [Forwarded ports, paused devices and fixed addresses](../tests/image/test_lists.py) and the [guest network](../tests/image/test_guests.py) run the same way and also need dnsmasq.
- The [contents test](../tests/image/test_budget.py) checks built images for size, kernel options, leftover files, private data, tuning, links and script syntax. It never prints a password. A fresh checkout can run the source suite without firmware. The test runner reports skips for checks that need missing binaries.
- With Node.js installed, both suites run the [panel polling test](../tests/image/test_page.js) using simulated requests and timers. It checks that Wi-Fi stops refreshing after startup and that a late response leaves a pending form alone.
- `--recheck` rebuilds in the work directory and compares all three outputs with the previous build. It leaves the existing outputs in place.
- The build defaults to six parallel jobs. Set `JOBS` when running the build script to change that limit.

| Output | Purpose |
| --- | --- |
| `openwrt/UF-WIFI-RAM.uImage` | RAM-only Linux image with a built-in initramfs and appended device tree |
| `openwrt/UF-WIFI.dtb` | The exact device tree embedded in the image |
| [SHA256SUMS](SHA256SUMS) | Hashes of both outputs |

A regular build regenerates the checksum file. Use `git diff HEAD -- openwrt/SHA256SUMS` to compare against the committed reference. Investigate any differences before a hardware test. The upstream device tree emits a known `unit_address_vs_reg` warning for `/soc`.

### Programs built from source

The router, WAN and both fiber images take nothing precompiled except the radio firmware. OpenWrt's own build system compiles the cross compiler, the C library and every program from the 25.12.6 release with its pinned LuCI and package feeds. The recorded passive image, its candidate and the bench tests keep the official binaries.

```sh
bash openwrt/stack/build.sh --download
bash openwrt/stack/build.sh
bash openwrt/build.sh --fiber-bank
```

- [stack/build.sh](stack/build.sh) keeps everything in `work/openwrt`, about 16 GB. Only `--download` uses the network. Run it once, then build any of the four images.
- [stack/seed.config](stack/seed.config) chooses the packages and the compiler options. [stack/tree.patch](stack/tree.patch) drops the ncurses requirement, which only `menuconfig` and the colors of the host's `hexdump` need.
- On Fedora, install `perl-FindBin perl-IPC-Cmd perl-File-Compare perl-File-Copy perl-Thread-Queue perl-Time-Piece perl-JSON-PP`. The script names any that is missing.
- [ramfs.py](ramfs.py) refuses programs whose archive differs from [stack/userspace.sha256](stack/userspace.sha256).

### Tuning for this board

These choices apply only to the images that share the internet connection.

- **Received TCP frames are not merged.** Linux joins them on arrival by default. No port here can split a frame or add a checksum in hardware, so the CPU would check, join, split and copy every frame that it forwards. [router.py](router.py) turns this off on the LAN ports and every network of the radio through `board.json`. In a virtual kernel, forwarding one full-size TCP frame from the LAN took about 6,740 instructions with merging and 2,700 without. QEMU counts instructions, not the waits for memory, so this says nothing about the rate of the board.
- **The Wi-Fi interrupt runs on the second core.** The fiber and Ethernet interrupt stays on the first, as described under [Sharing](#sharing).
- **The Wi-Fi threads stay off the fiber's CPU.** The radio driver receives and sends in kernel threads. [uf-router](gpon/uf-router) keeps the receivers off CPU 0 and the sender on CPU 1. The scheduler leaves a real-time thread like the sender where it last ran, even behind the fiber's packets on CPU 0. CPU 1 takes no packet interrupts. In a virtual kernel with a synthetic load of 64-frame polls on CPU 0, a stand-in thread waited about 0.65 ms there and 0.13 ms on CPU 1. The effect on the board is not measured.
- **The scheduler knows which logical CPUs share a core** (`SCHED_SMT`), so it fills both cores before it doubles up on one.
- **Memory is compared a word at a time.** The kernel compared the connection key of the fast path byte by byte on this processor. [memcmp.patch](gpon/memcmp.patch) saves about 9% of the instructions per forwarded frame, in both directions. The [test](../tests/driver/test_memcmp.py) checks it against a plain byte loop on the PC and on MIPS.
- **Tags move the two MAC addresses at once.** Each frame shifts them to add or remove the tag of the switch and that of a VLAN. The areas overlap, and there MIPS copied byte by byte. [memmove.patch](gpon/memmove.patch) takes 17 instructions instead of over 90, for each tag. The [test](../tests/driver/test_memmove.py) runs the kernel's own assembly.
- **Frames from the LAN skip a queue.** With merging off, DSA still put each one in the backlog of the same CPU and took it out again. [dsa-receive.patch](gpon/dsa-receive.patch) passes it straight on. `eth0` no longer tries to merge either, since it only sees frames with the tag of the switch. In a virtual kernel with a mock switch, a full-size frame from the LAN took about 3,230 instructions before the last two points and 2,980 after, and one that arrives alone 4,050 and 3,640. In the other direction only the shorter tag copy counts: 3,270 and 3,190.
- **Opening a connection takes fewer instructions.** The kernel looks up each connection by a hash made for 64-bit processors. [conntrack.patch](gpon/conntrack.patch) uses the kernel's own short version for 32-bit ones, which also has a secret key. The [firewall](gpon/uf-router) now matches a packet from a client once instead of twice and compares interface numbers instead of names. OpenWrt's packet and byte counts per connection are off, because nothing here can show them. In a virtual kernel, a DNS question went from 17,330 to 11,800 instructions and its answer from 9,340 to 8,130. The first packet of a TCP connection went from 18,300 to 12,740. The fast path itself did not change. The [test](../tests/driver/test_conntrack.py) checks the hash against the kernel's reference values and its spread over the table.
- **Upstream frames skip the PPPoE and VLAN devices.** The fast path of this kernel removed both headers itself on the way down, but sent every upstream frame through `ppp-wan` and `pon0.600`. [flowtable.patch](gpon/flowtable.patch) writes both headers in the fast path. In a virtual kernel, a full-size upstream frame went from about 3,660 to 2,540 instructions with PPPoE on a VLAN, from 3,040 to 2,330 with untagged PPPoE and from 2,950 to 2,520 with DHCP on a VLAN. A closed link still stops its connections at once, and the GPON driver still checks the generation and VLAN of every frame. These frames no longer appear in the counters of `ppp-wan`.
- **A forwarded frame skips work that changes nothing.** The fast path hashes and compares its connection key by words, leaves out the words that IPv4 never uses, and does not work out offload features for a plain frame that is only passing through. [fastpath.patch](gpon/fastpath.patch) takes a full-size frame from 2,452 to 2,108 instructions (14%) in the same virtual kernel, after the change above. The [test](../tests/driver/test_fastpath.py) compares it with the original code on the PC and on MIPS.
- **IPv4 NAT skips a redundant checksum update.** When a connection keeps its port, the router only needs to translate the address. The [forwarding benchmark](../tests/perf/test_forward.py) counted 59 fewer MIPS instructions per upstream frame and 62 fewer per downstream frame on established TCP connections. The [driver test](../tests/driver/test_fastpath.c) also covers port changes, both directions of translation and UDP.
- **Upstream frames cost less in the GPON driver.** [pon-tx.patch](gpon/pon-tx.patch) reads each frame before it leaves the cache, reads no descriptor before publishing one, and lets several CPUs prepare frames at once. Before, a second lock covered all of that work. The generation, stream, VLAN and deadline are still decided under the lock of the ring. The driver's own part of sending a frame takes about 356 instructions instead of 396, plus about 65 fewer in the locks around it. Only the board can show what the avoided waits for memory are worth. The [test](../tests/driver/test_pon_tx.py) compares the ring with and without the patch over 400,000 random operations.
- **The tags of a frame from the fiber come off in one step.** The switch adds its own tag in front of the customer VLAN. The driver removed the first and the kernel then removed the second, each with its own move of the addresses. [onu-receive.patch](gpon/onu-receive.patch) removes both at once, under the same checks. In a virtual MIPS kernel this saves about 450 instructions per frame with a customer VLAN and 170 without one. The [test](../tests/driver/test_onu_receive.py) runs both versions and the kernel's own VLAN code on the same frames.
- **The Ethernet driver creates the kernel's record of a frame on arrival.** It used to attach one to every buffer of the receive ring, where it waited 1,024 frames and left the data cache. [gmac-rx.patch](gpon/gmac-rx.patch) also prefetches the header, counts once per poll and skips a merging step that never matches a frame from the switch. It returns the last slot to the device before delivering a batch and skips delivery when the list is empty. In a virtual kernel, receiving one frame takes about 11% fewer instructions. A cache model on that trace shows 2.7 waits for memory per frame instead of 10.9. Only the board can tell the gain in time. The [test](../tests/driver/test_gmac_rx.py) runs the shipped loop against a model of the ring, with allocation failures, on the PC and on MIPS.
- **The Ethernet driver does less per transmitted frame.** [gmac-tx.patch](gpon/gmac-tx.patch) reads the descriptor of an Ethernet frame once instead of three times. These reads bypass the cache. It also leaves out two barriers and a repeated DMA step, and it no longer arms and removes a timer around every short burst. In a virtual kernel with simulated hardware, sending and reclaiming a full-size frame took 900 instructions instead of 1,024 in bursts of eight. The patch also closes a gap in which that timer, which covers a lost interrupt, was not armed after a batch for the fiber. The [test](../tests/driver/test_gmac_tx.py) compares both versions frame by frame on the PC and on MIPS.
- **A forwarded payload is not written back to memory a second time.** The board's DMA does not see the caches, so the driver told both levels to write back every line of a frame before sending it. The payload of a forwarded frame already lies in memory, where the device put it. [passing.patch](gpon/passing.patch) marks such a frame on arrival and confirms the mark when the fast path sends it on. [gmac-passing.patch](gpon/gmac-passing.patch) then writes back only the first 128 bytes of it and what was put in front. All other frames are written back in full. A full-size frame needs at most 6 lines per cache level instead of 48. With 32-byte lines in both levels, preparing it takes 324 instructions instead of 501 in a virtual kernel. The marks cost 10 instructions, and a short frame up to 35 more. Each avoided step is also a trip to the second level, which only the board can time. Frames from Wi-Fi do not carry the mark. The [test](../tests/driver/test_passing.py) keeps memory and cache apart, and the benchmark below does the same with the kernel's own fast path.
- **Cache instructions without the arithmetic around them.** For every DMA buffer and both cache levels the kernel worked out the length of a line, its multiples and a division. This CPU has 32-byte lines, so [cache-lines.patch](gpon/cache-lines.patch) puts the offsets into the instructions. The [test](../tests/driver/test_cache_lines.py) finds the same instructions on the same lines, in the same order, for 384,804 ranges. In a virtual kernel with 32-byte lines in both levels, a new receive buffer takes 346 instructions instead of 488, and a full-size frame to send 297 instead of 324. The Wi-Fi driver uses the same functions.
- **The driver hashes the connection of a LAN frame.** While the router shares the connection, each frame from the LAN moves to one of two other CPUs, picked by a hash of its connection. The kernel's general reader made that hash on the CPU that also serves the fiber: 1,409 instructions per frame in a virtual kernel. [gmac-hash.patch](gpon/gmac-hash.patch) does it in 72 for IPv4 TCP and UDP frames, from the headers that are being loaded anyway. Fragments, IP options and all other frames still go to the kernel. The [test](../tests/driver/test_gmac_hash.py) checks that a connection keeps its hash, so its frames stay in order, and that both CPUs get their share.
- **One doorbell for up to eight downloaded frames.** The receive loop sends a frame from the fiber on to the LAN by itself, and rang the transmit engine for each one: an uncached write behind a barrier that waits for all writes before it. With [gmac-doorbell.patch](gpon/gmac-doorbell.patch) the loop rings after every eighth frame that it takes from the ring, and once at its end. Other senders still ring at once. The [ring test](../tests/driver/test_rings.py) checks that limit in every poll and that no frame is left without a doorbell: 196,500 frames took 16,258 doorbells instead of one each.
- **A shorter queue in front of the fiber.** An upload filled the transmit ring, and a game or a call waited behind it for up to 400 ms. [pon-queue.patch](gpon/pon-queue.patch) aims at 100 ms. In the [model](../tests/driver/test_pon_slow.c) with the driver's code, one TCP upload over 30 ms to the server left a mean wait of 86 ms instead of 240 ms at 20 Mbit/s, and 72 ms instead of 295 ms at 10 Mbit/s. It used the line as much as before, within 0.1%, from 3 to 300 Mbit/s and up to 200 ms to the server. From about 100 Mbit/s the ring is the limit and little changes.
- **Short frames past a full upload.** A full ring refused every frame, also a name lookup, an acknowledgment or a call. Frames up to 160 bytes may now use a quarter more ([pon-short.patch](gpon/pon-short.patch)). In the [model](../tests/driver/test_pon_short.c) with ten uploads at 5 Mbit/s the ring lost 6.6% of them, and beside a sender that is 20% too fast 49 to 73% at 5 to 100 Mbit/s. Now it loses none, the line stays as full, and they wait 105 ms at most.
- **No queue above the transmit ring.** It held frames only when all 2,048 descriptors were in use or while another CPU was sending. Such frames are now dropped or wait for the lock. [gmac-queue.patch](gpon/gmac-queue.patch) removes it. In a virtual kernel, forwarding without it takes about 235 instructions less per frame, 9%. That applies to frames for the LAN ports. `pon0` never had one.
- **Two kernel options that slowed every frame are off.** `DEBUG_SECTION_MISMATCH`, a build check, kept small functions out of line in the whole kernel. `HIGHMEM` serves RAM above 512 MiB, which this board does not have, and looked up a mapping for every buffer handed to the hardware. In a virtual kernel with one CPU and most options of these images, a forwarded frame takes 5% fewer instructions without them. Handing its buffers to the hardware takes about 210 fewer on top, estimated from the measured cost of each call. The memory protections stay on. The [test](../tests/image/test_config.py) checks both lists of options.
- **The supervisors start few programs while nothing happens.** The checks run as often as before. The shell reads the files itself, and one run of [uf-lease](gpon/uf-lease.c) asks the kernel for the rest. Each check uses one socket for all route lookups and matches each answer by sequence number. A connected PPPoE session without traffic took about 22.3 million instructions per second in a virtual kernel and takes 2.8 million now. The VLAN list took 14 to 16 million per pass, every five seconds, and takes 1.3 to 1.6 million. The [test](../tests/image/test_idle.py) fails if a quiet second starts another program or if one of 23 changes goes unnoticed.
- **Programs and kernel are compiled for speed and for the interAptiv core**, with `-O2 -mtune=interaptiv` and without the compact MIPS16 instructions. OpenWrt's defaults favor size and a 24Kc core. In the kernel, choosing the core saves about 3% of the instructions per frame. Removing the memory protections would save less than 1% more, so they stay on. Among the programs, hashing takes 35% fewer instructions and compression 22%, nftables and ucode about 4%, the shell and certificates none. They take 13% more room.
- **Start-up does not wait for nothing.** The root filesystem's failsafe step slept for a second even with failsafe off, so it is left out. Procd runs each script again with `running` after starting it and ignores the answer, so `rc.common` leaves at once in that case. The images for bank 1 ask whether the Brazilian radio rules apply instead of sleeping for a second. On a virtual board the page opened at 3.7 s instead of 4.9 s after the kernel started and the access point at 4.3 s instead of 6.8 s. The times of the real board differ.
- **Wi-Fi asks for the radio and the LAN every second.** On the fiber image of bank 1, a check that failed once at power-on cost ten seconds. The total wait stays at 30 seconds.
- **The root filesystem is packed with an 8 MiB window**, like the kernel around it. That saves about 93 KB of flash reads.

Two small patches for the same images are about safety rather than speed. The [ring test](../tests/driver/test_rings.py) found both gaps. It runs the shared rings and the real Ethernet driver for hundreds of thousands of random steps against a model, on the PC and on MIPS.

- [gmac-timer.patch](gpon/gmac-timer.patch): a timer covers a lost interrupt on the transmit ring. It could stay off when the ring ran empty in the middle of a list of frames for the fiber.
- [gmac-open.patch](gpon/gmac-open.patch): a frame that arrived while the Ethernet driver was opening could lose its interrupt and wait for the next one.
- [pon-slow.patch](gpon/pon-slow.patch): an upload on a line below 6.3 Mbit/s closed the service, because the last frame in the ring needed more than a second. Now only a ring that returns nothing for a second is stuck. A slow line also gets a smaller share of the ring, so that OMCI answers behind an upload still leave in time. The [model](../tests/driver/test_pon_slow.c) covers 0.3 to 300 Mbit/s.
- **Programs and kernel are compiled for speed and for the interAptiv core**, with `-O2 -mtune=interaptiv` and without the compact MIPS16 instructions. OpenWrt's defaults favor size and a 24Kc core. In the kernel, choosing the core saves about 1% of the instructions per forwarded frame. Removing the memory protections would save less than 1% more, so they stay on. Among the programs, hashing takes 35% fewer instructions and compression 22%, nftables and ucode about 4%, the shell and certificates none. They take 13% more room.

[seed.config](stack/seed.config) holds the options for the programs and [build.sh](build.sh) those for the kernel.

To see what a change costs or saves per frame, run the benchmark after a router build:

```sh
UF_QEMU_SYSTEM_MIPS="$(command -v qemu-system-mips)" bash tests/run.sh --perf
```

[test_forward.py](../tests/perf/test_forward.py) builds a small kernel with the patches, options, compiler flags and firewall rules of the router. It forwards a connection between two simulated ports, directly, over a VLAN and over PPPoE. It fails when a frame leaves with wrong contents or takes more instructions than the stored number, by over 0.5% on the fast path and 2% elsewhere. The same sources give the same numbers on every run. The drivers of this board, the second core and the waits for memory are not measured. The kernel stays in `work/uf-wifi-build/perf`, about 1.1 GB. Give another folder after `--perf` to keep it elsewhere. The first run and a new compiler flag or option compile the whole kernel. After that a run takes well under a minute.

After timing each uplink, the guest keeps 200 TCP connections open from different LAN addresses to the same server. All clients use the same source port. The guest checks that one keeps its port, that the other 199 get distinct mappings and that replies sent in reverse order reach the correct clients with valid checksums.

### RAM candidate

The candidate includes [DHCP/IPoE](#dhcpv4-on-the-gpon-interface), a corrected IPv4 certificate generator for LuCI and the `uf-recover` command. It keeps the radio and WAN disabled at boot and GPON passive. The recorded image, checksums and bench kit keep their original paths. See the [test results](../docs/bench/RESULTS.md#ram-candidate).

Run the following commands from the repository root. Install bzip2 for the Mbed TLS archive. The test needs Bubblewrap, iproute2 and a static big-endian MIPS emulator. The first command downloads missing archives, including Mbed TLS 3.6.7. Use `bash openwrt/build.sh --candidate` for a cached build.

```sh
bash openwrt/build.sh --candidate --download
python3 -B openwrt/candidate.py
bash openwrt/build.sh --candidate --recheck
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash tests/run.sh --candidate
```

The three outputs are `UF-WIFI-RAM.uImage`, `UF-WIFI.dtb` and `SHA256SUMS` under `work/uf-wifi-build/next/`. The [candidate checker](candidate.py) runs the kernel, device tree and root filesystem checks. It also verifies the updated executables and LuCI files and confirms that IP forwarding is disabled. The build checks all three files in a temporary directory before publishing them locally. With `--candidate --recheck` it compares the rebuild byte for byte and leaves both sets of outputs intact. Using `--recheck` alone still targets the files in `openwrt/`.

- **LuCI** uses the pinned OpenWrt source for `px5g` and the existing runtime libraries. The new generator encodes `192.168.58.1` as a four-byte IPv4 subject alternative name. The test trusts the temporary self-signed certificate only in its client, checks rejection of a different IP and retrieves the packaged start page twice over HTTPS from MIPS `uhttpd`. A browser still needs to trust the fresh certificate for each boot.
- **Wi-Fi** recovery is manual. Run `uf-recover` without arguments inside the candidate to check an existing session created by `uf-ap`. Disabled and healthy sessions stay unchanged. A failed link gets one restart with an eight-second teardown limit and a readiness check for up to 15 seconds in AP mode or 40 seconds in WDS mode. A cable conflict in WDS or a failed restart triggers shutdown and removal of the managed key. The command refuses pending UCI edits and leaves an externally changed profile intact. Radio responses are simulated in this test. Client forwarding still needs physical verification.

For a bridge test with the candidate's own `uf-ap` and `uf-recover`, install the [bridge test dependencies](#optional-mips-emulation) and run the following command.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash tests/run.sh --candidate --bridge
```

The test detaches a virtual AP from the Linux bridge while the simulated radio reports a healthy AP. It checks loss of DHCP, runs the MIPS recovery command and verifies the lease and forwarding on all 20 paths. A second attempt injects a failure after the port rejoins. The command must remove the port again and restore the disabled profile while the wired LAN keeps working.

### DHCPv4 on the GPON interface

The candidate's [IPoE client](gpon/uf-ipoe) terminates IPv4 on the UF-WIFI. Keep fiber disconnected. Physical optical activation and the provider's handoff remain unverified. VLANs 303, 600 and 4083 are test values.

For a simulated service, open [Internet on the ONU](https://192.168.58.1/cgi-bin/luci/admin/network/ipoe) over the management LAN in the RAM candidate. After login, select the service and whether to reconnect, then press **Start DHCP**. Refresh to check the IPv4 status. **Stop DHCP** stops the panel's client even after a withdrawal. The [controller](luci/ufipoe.uc) rechecks the grant generation on submission and requests one temporary procd instance. The selection does not persist across boots.

The foreground command is `uf-ipoe {run|watch|await} {auto|untagged|VID}`. Use `run` or `watch` when a grant already exists. All modes require O5, known encryption state, a running guard and a clean interface before DHCP. Boot remains passive. The supervisor leaves the ONU identity and the transceiver unchanged.

Before the first grant, choose **Wait for O5 and start DHCP** in LuCI or run `uf-ipoe await auto`. Use `auto` only for a single service. For a known handoff, replace it with `untagged` or the provider's VID. The request holds one lock in RAM. It creates no VLAN, starts no DHCP client and leaves routes, DNS and forwarding unchanged while waiting. Use **Stop DHCP and cancel the wait** to cancel a LuCI request.

An unknown encryption flag delays startup. A blocked guard, a changed parent, a routing or resolver conflict, or an ambiguous automatic selection ends the wait. Two identical observations of an eligible binding, guard and handoffs at least one second apart move the request into `watch`. The supervisor rechecks the selected interface and authorization before starting DHCP.

- `uf-ipoe watch auto` selects the only authorized service. If several exist, the client refuses to guess or probe. A single grant alone cannot identify which service the provider uses for internet.
- `uf-ipoe run untagged` requests a lease directly on the already active `pon0`. The client leaves the parent up when it exits.
- `uf-ipoe watch 303` selects an explicitly authorized VLAN in 1–4083. The client can reuse an idle interface or create a temporary one. It only removes a temporary VLAN it created after checking its parent, interface index, flags and address count. The boot VLAN 600 must already exist.

When the provider's DHCP server starts late, `run` stops after one unsuccessful cycle. In `watch` mode, the same BusyBox client waits 15 seconds between cycles of up to four discovery packets, spaced three seconds apart. Retries stay on the authorized service while O5 remains valid. A local conflict, a malformed offer or a stopped DHCP process ends the session.

On withdrawal, `run` clears the lease and exits. `watch` stops the old DHCP client, removes its address and route, restores the resolver and closes a tagged interface. It waits for a strictly newer generation on the same interfaces, keeping the lock. The VLAN worker retains the selected learned interface by VID and interface index until the supervisor exits. A change to another service stops automatic selection. Press Ctrl+C or send `SIGTERM` to stop a foreground client, including while waiting.

The [candidate driver](gpon/onu-ipoe.patch) exposes `/sys/class/net/pon0/onu_handoffs` as a read-only snapshot. After `handoffs=v1 generation=N`, each entry contains `VID:ifindex:up:carrier:ipv4_count:stale`. The first entry uses 0 for an authorized untagged service. Tagged entries follow in ascending order. Index 0 means the interface is absent. An inactive grant returns `handoffs=unavailable`. The existing `onu_wan` diagnostic still reports only VLAN 600.

The supervisor checks the grant around the WAN reading and during lease installation. It validates the address, subnet, gateway, lease duration and DNS servers from BusyBox `udhcpc`. An existing default route or populated resolver blocks startup and recovery. The candidate disables IP forwarding and applies the [management subnet filter](gpon/onu-management.patch). It provides no NAT or internet sharing for LAN or Wi-Fi clients.

Before publishing the DNS settings, at renewal and while the lease is active, the MIPS [lease checker](gpon/uf-lease.c) checks the interface index, assigned IPv4 address and prefix. It asks the kernel which route would reach the gateway and each installed resolver, repeating the lookups in reverse order without forcing the source address or interface. The gateway and local resolvers must be directly reachable. Remote resolvers must use the leased gateway. A more specific route can break these checks even if the default route and resolver file are unchanged. It also requires a single default route, through this gateway and with the expected metric. The supervisor separately checks the lease expiry and the resolver contents.

The authenticated page reads a temporary `/tmp/uf-ipoe/state` record. It only reports a configured lease when the generation, VID, interface index, carrier and IPv4 count agree with the live driver. These local route checks send no traffic. Establishing public internet access requires an independent end-to-end test.

After building the candidate, install `dnsmasq`, `ethtool` and `unshare` in addition to the MIPS test tools. Run as an ordinary user.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash tests/run.sh --candidate --ipoe
```

The [test](../tests/image/test_ipoe.py) starts two isolated Linux networks inside Bubblewrap. The extra administrative capability in the private user namespace allows the second network namespace. Each network starts with only loopback. A virtual Ethernet pair carries untagged traffic or VLAN 303, 4083 or 600 to a local DHCP, DNS and HTTP server. The harness supplies synthetic driver attributes and reads the actual link and address state. It checks the kernel route, resolves a test name with the MIPS client and retrieves a page from a reserved test address. No packets go to a public resolver or website.

Allow several minutes for the VLAN 600 tests. The test pauses the provider before the first lease and again during a two-minute lease, keeping the GPON grant unchanged. It checks that the old address, route and DNS settings disappear before access resumes. Separate trials change the route to a resolver, withdraw the grant or replace it directly. The test also checks that old grants, late DHCP callbacks and a competing supervisor cannot restart the old session.

To exercise the kernel driver, build the candidate and install the [virtual kernel test dependencies](#optional-virtual-kernel-test). Run this separate test from the repository root.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" python3 -B tests/vm/test_vm.py --ipoe
```

The [diskless guest](../tests/vm/guest_ipoe.h) runs the packaged `uf-ipoe` unchanged on a temporary RAM filesystem. The MIPS shell and DHCP client use the guest driver's live sysfs readings. Native guest `ip` configures the network. The packaged MIPS `uf-lease` checks the resulting routes via netlink. On slower hosts, add `--native-tools` to `--ipoe` to use native text and file utilities in the guest. The shell, `udhcpc`, `uf-lease`, grant checks, packet checks and deadlines stay the same. The guest first checks that the client refuses an idle service. Only the client configures the WAN. An isolated peer serves DHCP and DNS. The test sends UDP in both directions and opens a TCP connection to the address returned by DNS, outside the local subnet.

The guest starts `await untagged` before provisioning. It checks the pending state, a silent DHCP peer, the original resolver and the absence of routes to the gateway and DNS server. After authorization, the guest checks DHCP, DNS, TCP and cleanup on untagged `pon0` and a newly created `pon0.303` while VLAN 600 stays down. On VLAN 600 the guest tests `run` through signal loss, supply loss and a switch isolation fault. It tests `watch auto` through a watchdog timeout. Each withdrawal must stop traffic, remove the address and default route, restore the resolver and preserve the management route. The host compares packet counts from both Linux interfaces with TX descriptor completions and accepted RX frames.

After the watchdog timeout, the guest holds the upstream peer's test VLAN down while measuring stale frame rejection on the shared RX ring. It checks that the peer's transmitted packet count does not change in this interval. The ONU supervisor keeps running independently. After the peer reopens, the same supervisor must obtain a different IPv4 address and DNS server on a newer grant. The guest checks DNS and two-way TCP traffic over the new route, sends `SIGTERM` and verifies cleanup. Candidate runs cannot use the recorded image's capture, replay or export options.

### RAM router

Use this profile only for isolated tests. **Keep the fiber disconnected. The router image exceeds the 4 MiB kernel bank. Never flash it.** Its distinct name, header and directory keep it separate from both the recorded build and the ONU-only candidate. The standard transfer and image checks retain their 4 MiB limit.

From the repository root, use the candidate build prerequisites, the `patch` command and a host with nftables, bridge, VLAN, connection tracking and IPv4 masquerade support. The isolated network test uses Bubblewrap, iproute2, ethtool, dnsmasq, nft, unshare, nsenter and a static MIPS emulator. The last command needs `qemu-system-mips` and builds a separate minimal Malta kernel with four logical CPUs from the pinned Linux archive. It also routes [1,024 connections](../tests/vm/test_flows_vm.py) and checks PPPoE against a [simulated server](../tests/vm/test_pppoe_peer.c), including a [difficult one](../tests/vm/test_pppoe_faults_vm.py): two servers, lost and refused answers, silence, forged hangups, other packet sizes and new addresses. `bash tests/run.sh --pppoe` repeats only the PPPoE tests on the kernel already built. Omit `--download` when the source archives are already cached.

```sh
bash openwrt/build.sh --router --download
python3 -B openwrt/router.py
bash openwrt/build.sh --router --recheck
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash tests/run.sh --router
UF_QEMU_SYSTEM_MIPS="$(command -v qemu-system-mips)" bash tests/vm/build-router.sh
```

The local outputs are `work/uf-wifi-build/router/UF-WIFI-ROUTER-RAM.uImage`, `UF-WIFI.dtb` and `SHA256SUMS`. The [router checker](router.py) verifies the MIPS image, kernel configuration, RAM placement, device tree, nftables libraries, scripts and boot policy. No network interface on the physical UF-WIFI is needed.

On this profile the radio and WAN start disabled. The **Internet on the ONU** button **Connect and share** and the foreground `uf-ipoe` command both request sharing. A valid O5 service and a checked IPv4 address from DHCPv4 or PPPoE are required. The lab uses `watch auto` with a single simulated service. No provider VLAN is assumed.

#### PPPoE with a user name and password

Choose **PPPoE** in **Internet on the ONU** and enter the login. For the command line, write the user name and the password on two lines of a private file, then start the session:

```sh
mkdir -m 700 /tmp/uf-pppoe
(umask 077; vi /tmp/uf-pppoe/login)
UF_IPOE_ACCESS=pppoe uf-ipoe await auto
```

- **Login** — Each field accepts up to 63 printable ASCII characters without spaces. The file stays in RAM. LuCI removes it when you stop the session. Neither field appears on a command line, in the page, in the service manager or in the state file.
- **Session** — `pppd` runs over the granted service, tagged or untagged. It answers PAP or CHAP, whichever the server requests. The MTU is 1492 and the firewall limits TCP segments to 1452 bytes. IPv6 is not requested, and it is turned off on the GPON link while connected. Only the [fiber image for bank 1](#ipv6-for-the-lan) can ask for it.
- **Retries** — In `watch` and `await` modes the ONU redials 2 seconds after the end of a session that worked for a minute. It waits 15 seconds after a shorter one, after a call without an answer, which ends after 9 seconds, and after the page itself hung up to turn the laser off. It waits 60 seconds after a refused login. The log has one line for a row of equal failures. `run` ends after one session. When the server renegotiates an open session, the ONU installs the address and the sharing again. If its check, once a second, meets the interface before pppd has finished, it redials instead. It also redials when the session is up but its address did not reach the supervisor within ten seconds, for example with a full `/tmp`. A DHCP client whose answer cannot be stored is stopped, so that the next start asks again. If the provider withdraws or renews the grant while the ONU installs an address, the ONU takes the change back and goes on with the next grant. When a DHCP renewal changes only the DNS servers, the ONU passes the new ones on to the LAN and keeps every connection.
- **Isolation** — The GPON driver cannot inspect IPv4 inside PPPoE. [uf-ppp](gpon/uf-ppp) installs equivalent rules for `ppp-wan` before dialing and removes them after the interface is gone.

PPPoE replaces only the DHCP step. It does not register the ONU with the OLT.

#### Sharing

The [router supervisor](gpon/uf-router) keeps global IP forwarding off. It installs an IPv4 nftables table, enables forwarding only on `br-lan` and the selected PON or PPP interface, and masquerades client traffic from `192.168.58.2` through `192.168.58.254`, so devices with a fixed address work too. The return path requires tracked NAT traffic. The AP uses the LAN bridge. The PON remains outside that bridge. The address filter does not authenticate individual clients.

The LAN DHCP server advertises `192.168.58.1` as the gateway and up to two upstream DNS servers during sharing. They stay on offer while the session is down, so that a device that renews then has internet again as soon as the session is back. Nothing is forwarded meanwhile. Stopping the supervisor restores management-only offers. LAN leases last two minutes. While sharing is closed, clients renew every 15 seconds, so they learn of other DNS servers and of the first opening soon. After a restart the server confirms the addresses that clients still hold. If it dies, `procd` starts it again after five seconds. The session and its connections go on meanwhile, and end only if the server stays away for a minute. The ONU does not run a DNS proxy.

Established TCP and UDP connections use the nftables software fast path. It skips the forward chain, the routing lookup and the bridge in both directions. The GPON driver still checks the generation and VLAN of every frame. A connection enters with the first packet that the client sends after an answer, so a DNS question and its answer never do. A Wi-Fi network added on the panel takes part too, even during a session. Closing the service removes the fast path and its table. The kernel is built with `-O2`, and frames from the LAN are handed to the second core. In QEMU, 4,000 packets of 1,492 bytes took about 40% less time upstream and less than half downstream. That says nothing about the rate of the board.

All devices together can hold 16,384 connections. The kernel's own choice for this RAM is 4,096, and one computer with file sharing can fill that for hours. No device could then open a page.

The firewall permission expires within ten seconds without a refresh from the supervisor. A separate process looks every second and then closes the fast path, so a hung or killed supervisor does not leave it open. A supervisor that goes on after a stall opens the fast path again. If the process is killed abruptly, its client, route, DHCP options, lock and inactive rules remain until the next session, which removes them before it starts. The same happens if a command fails during the cleanup. Use the panel's stop action or `SIGTERM` for normal cleanup.

The [fault test](../tests/image/test_sharing.py) runs the DHCP, PPPoE and LAN4 supervisors on a pretend board. In turn, each command fails, meets `SIGTERM` or meets `SIGKILL`. The LAN may never be forwarded without its rules, and the next start must work and leave nothing. `bash tests/run.sh` takes a sample of the commands and `--full` takes them all. See [test results and limitations](../docs/bench/RESULTS.md#ram-router).

### Fiber image

This is the RAM router plus the owner of the laser. **It is the only image that can transmit light.** It was never started on a UF-WIFI. The laser is off at power-on, after a reboot and until you press **Turn on the laser** on the page **Internet on the ONU**. Never flash this image.

```sh
bash openwrt/build.sh --fiber
python3 -B openwrt/fiber.py
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash tests/run.sh --fiber
```

The output is `work/uf-wifi-build/fiber/UF-WIFI-FIBER-RAM.uImage`. Its [board tree](fiber/uf-wifi-fiber.dts) differs from the bench tree only in GPIO 2, 4 and 30 and in the first I2C bus.

1. Open **Internet on the ONU** over the LAN or Wi-Fi.
2. Type the VLAN and the GPON password if the provider gave you them. Both may stay empty.
3. Confirm that the provider's fiber is connected and press **Turn on the laser**. The page shows the registration from O1 to O5.
4. Press **Wait for O5, connect and share**, with DHCP or with your PPPoE login.

The serial number, the MAC and the laser calibration come from the unit's own flash. Every start checks the calibration twice. A fault turns the laser off, and only the listed causes allow a new attempt.

### WAN image for bank 1

This profile is the router with three additions. PPPoE runs on **LAN4** behind a modem in bridge mode, the receive-only fiber test starts at power-on with the laser blocked, and the settings typed in LuCI stay in flash. The installer writes it to bank 1. Bank 0 stays untouched. The GPON side does not register with the OLT, so a saved serial, MAC or SLID does not reach it yet.

```sh
bash openwrt/build.sh --wan
python3 -B openwrt/wan.py
bash openwrt/build.sh --wan --recheck
UF_QEMU_SYSTEM_MIPS="$(command -v qemu-system-mips)" bash tests/vm/build-wan.sh
```

The build reads the panel login and the Wi-Fi passphrase from `private/installed`. The image contains the passphrase. **Never publish it.**

- **Flash** — Linux sees only two windows: 64 KiB of bank 1, read-only, and two 64 KiB blocks at `0x1a10000` for the settings. The boot loader, bank 0, calibration and board data have no device. [uf-settings](wan/uf-settings.c) writes the blocks in turn, with a checksum, so a power cut keeps the previous values. Before it erases anything it must read this image's own header through the first window.
- **Settings** — LuCI saves the values even while the fiber test holds the driver. They apply at once if the driver is idle, otherwise at the next power-on. The pages say which values exist and never show them. The values are not encrypted in flash.
- **LAN4** — It leaves the LAN bridge and carries only the PPPoE session, untagged or on one VLAN.

To install over the serial console, run `python3 -B openwrt/wan.py --install`. It refuses a bank 1 with unknown contents, reads everything back and selects bank 1 last. `--remove` selects bank 0 and blanks bank 1 and the settings. [test_wan_vm.py](../tests/vm/test_wan_vm.py) starts the packaged image on a virtual board with a flash chip and a simulated provider. It does not test the SPI controller, the switch or the radio.

### Fiber image for bank 1

This is the [fiber image](#fiber-image) made to stay in the device. Wi-Fi starts at power-on, and the settings and the data of the page **Internet** stay in flash. **The laser turns on by itself at power-on**, with the saved data, or without a VLAN and a GPON password when nothing is saved. The driver still blocks all light until the provider authorizes the ONU. The panel has no button to turn it off: unplug the fiber or the power for that.

The first version started on a UF-WIFI, but it refused every order with error 67. The kernel had left the bus of the laser chip without its pins. The driver now connects them itself and checks the result. The corrected version has not run on the board yet.

```sh
bash openwrt/build.sh --fiber-bank
python3 -B openwrt/fiber_bank.py
UF_QEMU_SYSTEM_MIPS="$(command -v qemu-system-mips)" bash tests/vm/build-wan.sh --fiber
```

The build reads the panel login and the Wi-Fi passphrase from `private/installed`. The image contains the passphrase. **Never publish it.** The settings tool is the one of the [WAN image](#wan-image-for-bank-1). A third flash window holds [programs and files](#programs-and-files-in-flash). LAN4 is a normal LAN port here.

1. At the PC, with the fiber disconnected and the serial console connected, run `python3 -B openwrt/fiber_bank.py --install`. It accepts only a blank bank 1 or one of this project's images there, reads everything back and selects bank 1 last. Bank 0 stays untouched. If a transfer fails, the installed image stays the one that boots. If a new image does not work, install a working one the same way and the saved data stay. `--remove` returns to bank 0 and erases them.
2. Take the device to the fiber. Join its Wi-Fi and open `https://192.168.58.1`.
3. On **Internet**, type the VLAN, the GPON password and the PPPoE login that the provider gave you, and save. Saving turns the laser off and on again with the new data.
4. Connect the fiber.

The router always reconnects by itself. The driver repeats its own attempts. If a protection ends them, for example the alarm for a burst that is too long, [uf-laser](fiber/uf-laser) turns the laser off, checks that it is off and starts again. It waits 10 seconds after the first failure, then longer, up to a minute, and never gives up. The pause is short again only after the line has worked for half a minute. While the chip does not confirm that it is off, no new attempt starts, only a new check.

The page **Internet** names what does not end by itself: no light, a router that the provider blocked, a refused login, a laser that did not start. If the provider opens no service for the saved VLAN, it lists the VLANs that the provider configured. The driver reports them in `onu_offers`, for this text alone. Only a grant opens a VLAN. A form that is refused comes back with what was typed, except the PPPoE password.

**Internet** also takes a name and an 802.1p priority for the VLAN. The name is only for the owner. Leave the priority at 0 unless the provider asks for another. If the provider's own rules state one, theirs counts. **GPON** has a list of up to eight other VLANs under **Advanced options**, each with a name and a priority. It stays in flash, and those interfaces stay out of the local network. [uf-priority](fiber/uf-priority.c) sets their priority in Linux. An older version of this image does not read settings that contain a name, a priority or a list. It treats the memory as empty.

**Devices**, **Port forwarding** and **Backup** change the network at home. All of it stays in flash:

- **Devices** lists who is connected, by cable or Wi-Fi. Up to 16 devices can have a name and a fixed address from `192.168.58.2` to `.254`. A device keeps its current address until it connects again.
- A device that the router never saw is marked **New** until you save something for it or press the button that you know them all. That mark, and when each device was last here, stay in memory only, so they start again at every power-on. The router looks at who is connected every four minutes, also with no page open. The type, for example phone or printer, is guessed from the name that the device sends. A type that you choose stays in flash.
- **Pause** on the same page stops the internet of one device, by hand or at daily hours, for up to eight devices. The device still reaches the others at home. It is known by its MAC address, so a phone with a random MAC can get around it. The hours count only after the clock was set from the internet.
- **Signal** on the same page says how well the router hears each Wi-Fi device: excellent from -55 dBm, good from -67, weak from -75, and very weak below that.
- **Name servers** on the same page are the provider's or two others. The router only announces them to the devices. Its own checks of the connection still use the provider's.
- **Port forwarding** opens up to 16 ports or ranges, each towards one device. They are open only while the internet session is. It needs a public IPv4 address: the page says when the provider shares one between customers (CGNAT). A port must be tested from outside, because the public address does not answer at home.
- **Backup** gives one text file with everything in flash, after the panel password. **The file holds passwords in clear.** A restore replaces everything or nothing and applies after a restart. It refuses files of another version and files that were changed or cut.
- **Undo the last save** on the same page goes back to the settings from before it. The flash keeps the last two saves, and the page tells when they were made and what changes, without any value. The older one is written again as a new save, so a power cut during it leaves the current settings. Doing it twice returns to them, also for private data that the undo took away. After private data was erased, such as the login or a password, the older save is erased too, and there is nothing to go back to.

An undo, a restore and an erased router change the flash, while the Wi-Fi and the standard pages go on with the settings in use until the restart. A save from those pages would bring the old ones back, so the router refuses it until then. The Wi-Fi page says so and changes nothing. A change on a standard page works, and a notice says that the store did not take it.

[uf-lan](fiber/uf-lan) hands these choices to dnsmasq and to the owner of the internet session. [uf-lists](fiber/uf-lists), a part of that owner only in this image, looks at them after each renewal of the firewall permission. A change is one nftables transaction, which also empties the fast path. Every other connection goes on and returns to the fast path with its next packets. A list that is damaged or refused leaves the ports closed and the internet working. An older version of this image does not read settings with these fields, the type of a device, the planned restart or the time of a save either. There is no button to wake a device over the network, because the image has no program that can send that packet.

**Wi-Fi** has the choices that most owners need. **Wireless (advanced)** keeps LuCI's page with all options:

- **Your network** changes the name and the password, suggests a strong password and turns the Wi-Fi off and on. A button shows the password with a QR code to join, and prints both on a card. No page contains the password before that.
- **Guest network** is a second name on the same radio, off until you turn it on, for some hours or until you turn it off. Guests have the bridge `br-guest`, the addresses `192.168.59.0/24` and their own DHCP server. They only reach the internet: not the LAN, the panel, the router or each other. No forwarded port leads to them. A time limit ends with a restart, and a guest network without one comes back. **Pause** and daily hours also work for guests, but most phones show another MAC address on each network. If the provider uses `192.168.59.0/24` itself, the guest network stays off.
- **Hours without Wi-Fi** turn the radio off every day or on some days, once the clock was set from the internet. The panel then needs a LAN cable. **Turn on now** or a restart brings the Wi-Fi back until the next time. After a restart that was planned the Wi-Fi goes off again as soon as the clock is right, some minutes after the start.
- **Channel** scans on request and suggests 1, 6 or 11, by the number and the strength of the other networks. It changes nothing by itself.

All of it is in `/etc/config/wireless`, in the same flash slot as before: the section `guest`, with `timed` for a limit in hours, and the section `plan`, with `hours` as two hex digits for the days, Monday first, and two times. An older version of this image keeps both. It ignores the plan, but shows the name of the guest network without a bridge behind it, so turn that network off first. [uf-wifi](fiber/uf-wifi) opens the guest network only with its firewall table in place, and [uf-lists](fiber/uf-lists) gives it the same permission as the LAN, which expires in the same way. Guests have no IPv6.

After signing in, **Internet** and **GPON** show the GPON serial number, the WAN MAC and the GPON password in clear. They never show the PPPoE login.

The panel has LuCI's standard menus:

- **Status** — Overview, [connection](#history-test-and-diagnostics), routing, firewall, logs, processes, channel analysis and realtime graphs.
- **Network** — Internet, GPON, devices, Wi-Fi, wireless (advanced), port forwarding, interfaces and diagnostics. Interfaces are for reading only.
- **System** — Name, clock, language and look, panel password and reset, backup, startup, scheduled tasks, software and restart. Startup is for reading only.

With JavaScript, the field on top of the menu finds a page by its name or by words like "password" or "DMZ". Press `/` to go there. The router's own pages show one part at a time, with tabs on top. Without JavaScript all the parts are there, one below the other. Until the panel password, the Wi-Fi, the provider's data and the internet are ready, the overview and **Internet** show these first steps. **Hide** ends that for good.

When a saved change only takes effect after a restart, every page says so, with a button. [uf-restart](fiber/uf-restart) waits for the flash and lets the PPPoE session end before it restarts. The page counts down two minutes and returns to the panel. The browser may warn about the certificate again. **Restart** can also plan it for some days and an hour. It is off by default. A planned restart needs the time from the internet and at least two hours of running, and is left out if the flash is busy for ten minutes. The history says afterwards that it was planned.

**Scheduled Tasks** is the standard page for cron. The tasks run as root, and only once the clock was set from the internet. [uf-keep](panel/uf-keep) also puts them in the same slot of the settings store as the system settings, which has room for about 2,900 characters in all. Longer ones are only in their own file, and not in a backup.

**Software** adds programs from OpenWrt's official servers: get the list, search, install. [packages.py](packages.py) gives the package manager a list of what is really in this image, and that list asks for exactly these versions. A program can therefore not replace a file or a package of the router. One that needs a kernel module is refused, because this kernel has no modules, and the servers' ones are for another kernel.

- **After a restart** — The programs and their settings are [in flash](#programs-and-files-in-flash) and work without the internet. [uf-packages](panel/uf-packages) also keeps up to 24 names and the changed settings below `/etc` in the settings store, about 3 KB compressed, so that **Undo** and a backup include them. If these settings are too long, the store only has the names, and the page says so. Installing or removing a program with `apk` over SSH counts too.
- **Power cuts** — An order is written down before it begins. If the power goes in between, the next start finishes it, for an installation once the internet works.
- **Space** — About 5 MB of flash, where programs take roughly half their size. The page shows what is free and refuses what does not fit. If the flash fills up during an installation, the program is taken out again.
- **Trust** — The servers are asked over HTTPS, and every list and package needs OpenWrt's signature. A program works as root and can do everything, so the checks above are against accidents, not against a bad program. Nothing from the internet reaches a service of a program: the firewall still drops what the router did not ask for.
- **SSH** — `dropbear` works. The user is `root`, with the panel's password.
- **Pages of LuCI** — `luci-app-…` packages work if they need no kernel module. Sign out and in again to see them in the menu.

### IPv6 for the LAN

It is off until the owner chooses **IPv6** on the Internet page of the fiber image for bank 1. The choice is the field `six` in the settings. An older version of this image does not know that field, so turn it off before going back to one. [uf-six](fiber/uf-six) then runs beside the IPv4 session, as a second instance of the same service. It starts after IPv4 works, closes with it, and a fault in it costs only IPv6.

- **Prefix** — `pppd` also offers IPv6CP. Without PPPoE the VLAN gets a link-local address. `odhcp6c` asks for a prefix by DHCPv6, and the LAN gets the first /64 of it. A provider without IPv6, or without a prefix, changes nothing for IPv4, and the page says so.
- **LAN** — `odhcpd` only sends router advertisements. Name servers still come over IPv4, so the owner's choice counts for every device. Prefixes last at most an hour on a device. `/etc/uf-six` keeps the last ones in flash, and an old one is taken back after a new connection or a power cut.
- **Firewall** — The table `ip6 uf_six` is there from the start-up on, also with IPv6 off. From outside only answers get in, to the LAN and to the router. A device can send only from its own prefix. Forwarded ports and guests have no IPv6.
- **Paused devices** — The IPv4 supervisor writes down the devices that are paused at the moment, also by their hours. `uf-six` blocks the same ones within seconds and empties the fast path. Without that list IPv6 stays closed.
- **Forwarding** — The switches for all interfaces stay off. `force_forwarding` opens only `br-lan` and the link of the session. The permission in the firewall expires after 30 seconds if the service hangs. A connection already in the fast path goes on until the link closes.

Without PPPoE, router advertisements of the provider arrive as multicast, on a GEM port that this driver does not receive. The default route then leads to the DHCPv6 server's link-local address.

### Protection at home

- **Panel password** — LuCI lets anyone on the LAN try passwords as fast as the router can check them. [ufgate.uc](panel/ufgate.uc) counts them. An address has 5 attempts, then waits 5 seconds, and twice as long after each further one, up to 15 minutes. All addresses together have 20 and then wait up to 30 seconds, because an address is easy to change. A browser that signed in before has its own count, so nobody can keep the owner out. The page for the password and the backup count too. The counts are in RAM. The Password page shows how many there were and where the last one came from. `/ubus` accepts no sign-in.
- **Wi-Fi** — The Wi-Fi page offers WPA2, WPA2 with WPA3, and WPA3 only, for the home and the guest network. With WPA2 someone who records a device joining can try passwords at home, also in the mixed mode for devices that still use WPA2. A long password is the protection there. Management frames are protected with WPA3. The MT7603 leaves their group key to software. This was tested with simulated radios only.
- **Network → Security** — The page shows how the network is protected now, and has the choices of [uf-guard](fiber/uf-guard). Its rules only refuse. They have tables of their own, which are there from the start-up on, with or without a session. The flash field `guard` holds the letters.

| Choice | At first | What it does |
| --- | --- | --- |
| `l` | on | Nobody on the LAN can pretend to be the router: false ARP answers for its address, DHCP answers, and IPv6 router news are dropped. |
| `p` | on | The LAN and the guests do not reach TCP 23, 25, 135-139, 445 and 2323, or UDP 135-139 and 445, on the internet. |
| `f` | on | SYN, UDP and ping floods. A device gets 100 new connections a second towards the internet, after 500 at once, and 50 a second and 20 pings a second towards the router. At a forwarded port an address outside gets one a second, after 60, and all of them together 50 a second, after 300. A connection that nobody completes is forgotten after 30 seconds, and the router answers with SYN cookies when its own queue is full. |
| `s` | on | An address that tries ten different closed ports within about two minutes does not reach the forwarded ports for an hour. The same port again and again does not count. |
| `i` | on | A device that opens TCP connections to more than about 100 different addresses at the same port within a minute (1000 at ports 80 and 443) behaves like a virus that spreads. It loses that port until ten minutes after its last try. A device that asks for most addresses of the home only appears on the page. |
| `g` | on | PPTP passthrough. The kernel follows the calls, so several devices can use one server. WireGuard, OpenVPN, L2TP, and IPsec over UDP need no help. |
| `x` | off | The FTP helper, for the active mode. |
| `t` | off | The TFTP helper, for a server on the internet. |
| `u` | off | UPnP by [uf-upnp](fiber/uf-upnp.c), a small program without rights. A device opens ports from 1024 on, only for itself, up to 16, and 32 for all. Remote desktop, databases and other services that belong at home stay closed. Each port ends after a week at the latest, after a restart, or when another device has the address. The Port forwarding page lists them, and the owner's rules come first. |
| `b` | off | Networks of criminals are out of reach, and do not reach the forwarded ports. [uf-drop](fiber/uf-drop) fetches the [DROP list](https://www.spamhaus.org/drop/) of The Spamhaus Project once a day and keeps the last good one in flash. A list with one wrong line, or with a private or too broad network, does not count, and one that is older than 30 days ends. |
| `a` | off | A new device has no internet until the owner allows it on the Devices page. Those that are here at that moment stay allowed, up to 64 in the flash field `known`. Guests are not asked about. |
| `d` | off | Questions to other name servers go to the first one that the owner chose, and DNS over TLS is closed. It needs fixed name servers. Some of the choices block malware, adult content or ads. |

- **Always on** — The firewall keeps the state of each connection (SPI). From outside only answers come in, and what a forwarded port expects. A TCP connection to a forwarded port has to begin with a SYN. The router does not answer pings, and its pages are closed towards the internet.
- **Caught now** — The page lists who is shut out at this moment, with the name of the device, the reason and the minutes left. **Release** forgets it.
- **Helpers (ALG)** — A helper reads the control connection and lets in what both ends agreed on. A web page can abuse that to open a port of the device that shows it, so FTP and TFTP are off at first, and ports below 1024 stay closed. There is no helper for SIP: phones and providers handle the address translation themselves, and a helper often breaks their calls.
- **What uf-guard cannot do** — A flood that fills the fiber can only be stopped by the provider. A scanner can invent the address of someone else and so shut that one out of the forwarded ports. Two devices on the same Wi-Fi talk through the radio, and their frames never reach the rules. A browser with DNS over HTTPS goes around the chosen name servers. A device is known by its MAC address, which it can change: phones have a private one for each network, and someone who copies an allowed one gets in.
- **Before an older image** — It does not know the fields `guard` and `known`, or not all of the letters. Bring the choices back to the first ones, and turn IPv6 off, before you install one.
- **Not covered** — A new image is checked for damage, not for its origin. Install only images that you built.

### Update from the panel

**System → Update** takes a new `UF-WIFI-FIBER-BANK1.uImage` from the browser. The first image with this page still goes in over the serial console.

1. The browser sends the file in parts of 512 KiB, because the web server ends a program after 25 seconds. The parts stay in RAM.
2. [uf-image](fiber/uf-image.c) checks the name, the addresses, the size and both checksums. The page shows the CRC32 of the image in flash and of the file, and waits for a confirmation.
3. [uf-update](fiber/uf-update) writes the file and restarts. Linux runs from RAM, so the internet and the panel go on meanwhile.

**A power cut during the write needs the serial console.** Two images do not fit in bank 1, U-Boot starts it at one fixed address, and Linux cannot reach the options of U-Boot. So the new image takes the place of the running one:

- The first 256 KiB get the mark of the serial installer, then the blocks follow from the end to the start, and the header is last. Until then U-Boot finds no image and stays at its prompt. `fiber_bank.py --install` knows the mark and continues.
- Every block is read back and tried up to three times. At the end the whole image is compared.
- If the write fails or its program dies, the router goes on from RAM. Every page says so, nothing in the panel restarts it, and **Update** can write again.
- The settings can be read during the write, but not changed.

[test_image_tool.c](../tests/image/test_image_tool.c) cuts the power at every erase and write of a simulated flash. [test_update_vm.py](../tests/vm/test_update_vm.py) goes through the page on the virtual board, with small images because its flash is small. No update has run on a real board yet, and the time that it takes there is not known.

### Programs and files in flash

The system still unpacks into RAM, so the image itself never changes. A JFFS2 file system at `0x1a30000`, 5.4 MB that no other part uses, lies over all of it. Whatever the owner changes, adds or deletes goes there: programs, services, settings, files anywhere outside `/tmp`. [uf-root](fiber/uf-root) puts it in place before the first program starts:

- **First start** — Only a blank or an own file system is used. Anything else stays untouched until you erase it on **Software**, and the router works without that space.
- **A bad start** — A counter in flash goes back to zero a minute after the start-up, if the panel answers, and at a restart in good order. After three starts that did not get there, the next one leaves programs and files out, and every page says so. The restart after that tries with them again. Switching the router off early three times has the same effect.
- **A full flash** — 192 KB stay reserved, so that the router still starts, and files can be deleted. The settings have their own place.
- **An update** — A new image brings its own files. The owner's settings, start-up links and added files stay. The programs were made for the old image, so the router gets them again by their names once the internet works.
- **Undo and backup** — These work on the settings store. At the start-up a file in `/etc/config` counts, unless the store changed since both were the same. The rest of the owner's files is not in a backup.
- **Erase everything** also erases this space, block by block, at the next start. A power cut before or during it does not leave remains. `--remove` of the installer does not touch it, so erase first if you give the router away.
- **Wear** — A start-up without changes writes only the counter. Logs, the history, the list of programs from the servers and who is connected stay in RAM, because each line would wear out the flash.

Nothing here is encrypted.

The board has no clock. [init-clock](fiber/init-clock) sets the time from ntp.br once the internet works, so that the log has real dates. [uf-clock](fiber/uf-clock) notes that this happened, for the daily hours of the devices and the Wi-Fi.

The LAN, the WAN and the Wi-Fi keep their MAC addresses after every power-on. Computers then recognize the network, and the provider sees the same router. [init-mac](fiber/init-mac) derives the first two from the radio's calibration data, and a [patch](wifi/bssid.patch) of the radio driver the third. A WAN MAC saved on **GPON**, or found in the flash of the unit, counts instead.

The standard pages for DHCP, DNS and the firewall are left out because the image sets these itself and would ignore a change. The pages for flashing, SSH, LEDs and mounts are left out too. The lights cannot be turned off at night: Linux does not know yet how the ones on the front are connected.

An order goes on if the browser leaves. The web server ends the program of an abandoned request, so that program only waits: another one, in a session of its own, does the work under a lock. Orders come one at a time, and one that waits longer than ten seconds is refused without a change. The browser sends a form only once. If that program dies between "off" and "on", [uf-laser](fiber/uf-laser) brings the line to what the owner chose last.

[panel.py](panel.py) takes the standard pages unchanged from the pinned root filesystem and checks them against one digest. The menu, the permissions and the pages for the fiber are in [panel](panel). The pages read their data over `/ubus`, which refuses everything but a permission check and the list of features without a session. A change on **Wireless** or **System** is applied and saved in the same flash slots as the operator's data. If the saved Wi-Fi does not start, the original network comes back. If you remove the last network on **Wireless**, Wi-Fi stays off after a restart too. When a change could not be saved, for example because a list is too long, every page says so. If you forget the panel password, run `uf-settings erase` and `reboot` on the serial console. This erases everything saved.

The panel costs the CPU as little as the standard programs allow:

- [uf-compile](panel/uf-compile) turns the server's scripts into bytecode in the background, once per start-up. In a virtual board, the Internet page went from 104.4 to 30.0 million instructions and the overview from 51.1 to 18.0 million. The pages are the same, byte for byte.
- **Overview** and **Internet** ask for the state of the connection every five seconds over `/ubus`, through [uf-panel.uc](panel/uf-panel.uc). An answer takes about 8.4 million instructions instead of 96.4 million. The Internet page is fetched again only when that state changes.
- HTTPS uses ChaCha20, because this CPU has no AES instructions. AES-128-GCM took nine times as many instructions per byte. A client that offers TLS 1.3 with AES only is refused, even if it also knows TLS 1.2. Turn off TLS 1.3 in it to connect with AES-128-GCM.
- A connection stays open for two minutes. Each new one costs about 33 million instructions.

### History, test and diagnostics

**Status / Connection** says how the connection is, how often it was interrupted and for how long, and lists the last 200 events with their likely cause.

- **History** — The services append one line per change with [uf-note](fiber/uf-note), without starting a program. [ufevents.uc](fiber/ufevents.uc) turns the lines into the list and the sums when a page is read, or after every 16th line. All of it stays in `/tmp/uf-events`, under 100 KB in normal use, and a restart erases it. If a line cannot be written, the connection goes on without it. Events carry the time since power-on, so their dates are right even if the clock was set later. What the owner does on the panel is listed, but does not count as an interruption.
- **Test connection** — Light, registration, VLAN, address, DNS and web, in this order, up to the first that fails. It asks the provider's name servers for `example.com` and requests that page. Each of these two steps has five seconds.
- **Reconnect** — Starts only the internet client again. The laser gets no order.
- **Download diagnostics** — One text file from [ufconn.uc](panel/ufconn.uc). Driver states and sums pass through a list of allowed fields. Lines of the system and kernel log come only from the router's own services, and known secrets, addresses and long numbers are taken out. Other text could still hold something personal, so read the file before you send it.

**Internet** shows the address that the provider gave, and says so when it is shared (`100.64.0.0/10`) or private, because then nobody can connect from outside. If the provider delivers exactly one VLAN and it is not the saved one, a button saves it. The page shows the speed while it is visible, and the traffic since power-on.

The driver has no reading of the optical power and no BIP or FEC error count, so the panel shows only its alarms and the frames with a wrong checksum.

### Languages

The panel starts in English. **System / System / Language and Style** also offers "Português do Brasil", for every page, the sign-in and the search in the menu. The choice is saved in flash like the rest of that page. "auto" follows the browser. Logs, the diagnostics file and the settings file stay in English.

- The sources hold only English. A text goes through LuCI's `_()`, and one with a value inside is one text for `sprintf`, so that its words can change places. States are compared by code, never by text. [ufwords.uc](panel/ufwords.uc) serves the programs that run without a page.
- [pt_BR.po](panel/pt_BR.po) has the translations of the panel's own texts. The files shared with other images get their `_()` in [fiber_bank.py](fiber_bank.py), so those images stay as they are.
- [translation.py](translation.py) builds two catalogues without any other tool: one in LuCI's format for the server's programs, and a script for the browser, which keeps it. LuCI's own texts come from the pinned source, compared with a digest. Only the entries whose `#:` line names a file of this image go in. An entry of pt_BR.po with such a line replaces a translation of LuCI.

`python3 tests/image/test_translation.py` finds a new text without a translation, a left-over one, a missing value or tag, and a text outside `_()`.

### Tests of the panel

`bash tests/run.sh --panel` runs these parts with the programs from [stack/build.sh](stack/build.sh) and needs `UF_QEMU_MIPS`, as explained under [Optional MIPS emulation](#optional-mips-emulation).

[test_fiber_bank_vm.py](../tests/vm/test_fiber_bank_vm.py) starts the packaged image on a virtual board with a flash chip, a simulated radio, a simulated driver and a simulated provider. It does not test the laser, the PON MAC, the switch or the real radio. With `lan` after its name it runs only the scenes of the devices, the ports and the backup, and with `system` only those of the undo and the restarts. `six`, `six-change` and `six-plain` run those of IPv6, whose provider and station are in [peer_six.h](../tests/vm/peer_six.h). `lock` runs those of the sign-in and WPA3, and `guard` attacks the protections of the Security page from inside. `open` floods and scans the router from outside, and tries PPTP, FTP, TFTP and UPnP. [test_guard.py](../tests/image/test_guard.py) and [test_upnp.py](../tests/image/test_upnp.py) check the same rules and the UPnP program in private network namespaces. With `guest` it runs those of the guest network, the hours and the channel, with three simulated stations that join by WPA2 and [send their own frames](../tests/vm/test_station_peer.c). [test_packages_vm.py](../tests/vm/test_packages_vm.py) adds programs from a small server of its own, and [test_files_vm.py](../tests/vm/test_files_vm.py) checks the file system in flash with power cuts, bad starts, an update, a full flash and an erasure. Their virtual chip has only 1.8 MB for it.

### Optional MIPS emulation

After building the image, install Bubblewrap and a static big-endian MIPS user-mode emulator on a Linux host with unprivileged user namespaces. Run as an ordinary user. If the emulator is outside the search path, set `UF_QEMU_MIPS` to its absolute path.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash tests/run.sh --mips
```

The suite runs in a separate user and network namespace. The guest sees UID 0 for local ubus access and temporary directories for runtime files. The tests use the verified image's BusyBox shell, UCI, jsonfilter, ucode, ubus daemon and client. The [GPON tests](../tests/driver/test_mips.py) use synthetic driver files and a private Unix socket. The [Wi-Fi and Ethernet tests](../tests/image/test_wifi.py) simulate radio, bridge, netifd and link responses. This checks userspace behavior without booting the kernel or transmitting frames.

To exercise Linux bridge address changes, packet forwarding and DHCP, install iproute2 with `/usr/bin/ip`, `awk` and a host-native `dnsmasq`. Use the same unprivileged account.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash tests/run.sh --bridge
```

The [bridge test](../tests/image/test_bridge.py) checks that only loopback exists in a separate network namespace before creating a temporary bridge. The image's MIPS BusyBox changes its MAC twice and restores the initial address. The host's `ip` tool runs inside that namespace to verify each result. The test uses simulated board paths and carrier readings. It has no access to the PC's network interfaces.

Bubblewrap grants NET_ADMIN, NET_RAW and NET_BIND_SERVICE inside the private namespace for this test. Four virtual LAN ports and one virtual AP bridge port exchange frames with 1,500-byte payloads. Each port goes down and returns. The test waits for forwarding, relearns each source and checks 24 unicast frames per directed pair (64, 512 and 1,514 bytes). All 20 pairs must deliver in order without additional copies on other ports or PON. The host daemon uses the lease policy extracted from the image's [init script](luci/init). The test checks five distinct DHCP leases, address retention after recovery, absence of router and DNS options and separation from a sixth PON link. It does not use a radio or test Wi-Fi association.

The concurrent bridge test runs before the outages, with each port down in turn, and after all recoveries. One sender per active peer exchanges 48 frames per directed path. It checks ordering and contents per path, listens for stray copies on all sockets and compares both ends of each active veth with Linux packet, byte, error and drop counters. Each run delivers 4,800 test frames across seven intervals. The reported time includes thread scheduling and receive processing on the host. It cannot measure the board's DMA or radio performance.

### Optional virtual kernel test

To export all ten records from one run, choose ten new filenames in an existing directory. The guest checks the service binding and GMAC counters around each of 11 IP tests, verifies DNS reply interfaces and times four withdrawals through the first UDP exchange on the new grant.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" python3 -B tests/vm/test_vm.py --traffic traffic.json --recoveries qemu.zip --queues queues.json --gmac gmac.txt --scheduler scheduler.txt --endpoints endpoints.txt --omci omci.csv --descriptors descriptors.json --signal signal.json --gem gem.json
python3 -B openwrt/gpon/omci_history.py omci.csv
python3 -B openwrt/gpon/gem_history.py gem.json --traffic traffic.json --qemu-series qemu.zip
python3 -B openwrt/gpon/tcp_history.py endpoints.txt --traffic traffic.json --qemu-series qemu.zip --csv
python3 -B openwrt/offline.py --omci-descriptors descriptors.json --json
python3 -B openwrt/offline.py --traffic traffic.json --qemu-series qemu.zip --json
python3 -B openwrt/offline.py --olt openwrt/examples/olt.json --onu openwrt/examples/onu.status --queues queues.json --json
```

To preserve a local run, add `--capture work/my-run` to the `test_vm.py` command above. The parent directory must exist. The test creates a new private subdirectory and keeps `host.log` and `console.log` there, even when the run fails. Recheck that pair with `python3 -B tests/vm/test_vm.py --replay work/my-run/host.log work/my-run/console.log` and new export paths. A second capture using that directory will fail without replacing either file. Keep these logs local. The ten compact exports omit the console. On close the host records the byte count and SHA-256 of the raw console. Replaying a new capture checks both before any exports. Earlier headers still use their original checks. A digest detects an accidental substitution while the host record stays intact. It cannot authenticate the source of both files. Older runs without the LOS event block still support their original exports.

To check existing files in place, add `--verify-exports` to `--replay` and supply one or more of the original export options. This compares only the selected files, byte for byte. A mismatch, missing file, duplicate path or symlink fails the check. For example, to compare the GMAC and scheduler records from a single run, use the following command.

```sh
python3 -B tests/vm/test_vm.py --replay work/my-run/host.log work/my-run/console.log \
    --verify-exports --gmac gmac.txt --scheduler scheduler.txt
```

Use `python3 -B openwrt/gpon/signal_history.py signal.json --traffic traffic.json --qemu-series qemu.zip` to match the 13 LOS events to the same run. Add `--console work/my-run/console.log` to verify the individual event records as well. The [offline comparison guide](../docs/bench/PREPARATION.md) includes a separate pair of fictional optical time series.

The [OMCI matrix](gpon/omci_history.py) covers a fresh O5 after the last data service is retired. Its CSV contains metadata for 42 requests and their 42 identical retries. Use `python3 -B openwrt/gpon/omci_history.py omci.csv --console work/my-run/console.log` to compare the matrix and its timings with that capture. The guest checks the synthetic inventory locally and omits attribute values and frame contents. The current replay requires the `mib=v2` record. Earlier consoles lack the full inventory checks.

The [descriptor observer](../tests/vm/guest_descriptors.h) records the GMAC control words before and after each ownership change for those same requests. The [decoder](gpon/descriptor_history.py) checks all 168 descriptors against the queue selection, ordered MIB steps, message lengths and ring positions before writing a file. A capture with `mib=v2` from before the observer was added can still reproduce its seven original outputs. Requesting `--descriptors` requires the extra observations.

Without `--capture`, the host record and console live in the temporary test directory. Normal cleanup removes both. If an interruption leaves the completed pair there, use the two original paths explicitly with `--replay HOST CONSOLE` and new export filenames. An interruption before the host records the digest leaves the console available for diagnosis only. This option requires the current RAM CRC, the same absolute console path, exactly one completion followed by guest power-down, and all the normal checks. It rejects partial runs. Both input files must be local files up to 64 KiB each. Private logs stay on the test PC. This check establishes consistency of a local run only.

The [endpoint export](gpon/endpoint_history.py) includes 44 Linux interface readings, the RAM CRC and a digest of the traffic JSON. Version 2 adds 14 route checks paired with the DNS records, four withdrawals and five pairs of rejected management routes. Version 3 also ties four shared RX checkpoints to the same run’s recovery archive. Version 4 adds 12 LAN application observations with monotonic times outside the PON traffic windows. Version 5 adds TCP counters for each of the 11 rounds. Version 6 also requires a management filter summary and a verified HTTPS response after every LAN exchange. Each run includes the counters for both base devices, `pon0` and `ufwan0`, before and after the IP exchange. The guest reads each pair twice around the DMA snapshot and keeps the same binding. It allows up to ten attempts to get stable counters at each boundary. A new error or drop, a counter regression or a disagreement with DMA invalidates the run. Prior drops outside the window are preserved. These counts include protocol traffic and cannot be substituted for application goodput. Older JSON and ZIP exports remain readable by the offline checker. Replaying a console through the current guest tests requires the route and shared RX observations as well. The offline reader still distinguishes v1 without route results and v2 without the late RX checkpoints.

The standalone [uf-route](gpon/uf-route.c) is built in `work/uf-wifi-build/` for MIPS. It stays outside the RAM image. The [reader](gpon/uf_ipv4_route.h) asks Linux to resolve the data peer and resolver using destination-only IPv4 lookups in both orders. It requires the expected interface, preferred source and next hop on the main routing table. An absent path requires a matching kernel reply with `ENETUNREACH` on every lookup. The program sends no application data, makes no name resolution request and installs no routes. The fixture supplies the DNS exchanges independently. See [preparation](../docs/bench/PREPARATION.md) for the supported network profile and interpretation.

The [scheduler export](gpon/scheduler_history.py) records the active generation, successful installations and restored reservations at four points. The final counters include upstream commands that reached the device before an error. Replaying a console requires each checkpoint between the matching service events and the shutdown summary between the GPIO and GMAC counters. The guest checks the kernel warning flag after module removal. For Linux 7.3 and newer, the [guest compatibility header](../tests/vm/guest_workqueue.h) selects the per-CPU queue for the watchdog in the guest transport object. The pinned MIPS kernel is built without this header. Files produced by earlier runs remain separate.

The [GMAC export](gpon/gmac_history.py) uses v9 for new runs. It starts with the rest checks of the OMCI stream (`txstream`), the stream cycles (`omcctx`) and the frames dropped while ring 2 had no session (`rxkept`). The `irqowner` line records two successful GMAC IRQ registrations, one rejected foreign action and eleven rejected operations with the stale binding. Eight more rows count RX2 operations, I²C, storage, ownership, admission, IRQ, fence and ring checks, and the last row covers the GMAC stop. The host verifies the separate `rxclean` record before publishing files. The `rxclean=v2` console record covers initial allocation failures, storage changes between claims, reuse and calls into the data scheduler with an obsolete IRQ registration. The original `rxclean=v1` captures remain replayable with their own headers. New private capture headers list the required evidence so a missing block cannot silently produce a legacy export during replay. The exports v1 to v8 of earlier guests stay readable. No DMA addresses, frame contents or identity values are exported.

The [traffic fixture](../tests/vm/guest_path.h) queues both directions before draining either peer and checks each byte against a run and direction marker. The JSON and ZIP files omit the full console. The traffic JSON stores the SHA-256 of the paired archive. The queue JSON includes the virtual request and six independent device readings for the first captured service. Scheduling under emulation and setup delays affect every timing. See the [measurement guide](../docs/bench/BENCH-GUIDE.md#traffic-and-recovery-on-qemu) for units and limits.

The [driver test](../tests/vm/test_vm.py) compiles the native ONU code with a synthetic switch into a temporary x86-64 guest module. It boots a diskless QEMU guest without a NIC, runs the image's MIPS BusyBox and console editor, and checks the kernel interface through sysfs and `ip link`. Only the guest loads the module. The test checks the controls and teardown without emulating the physical RTL9607C.

The [virtual optical bus](../tests/vm/guest_status_bus.h) deliberately requests a second client at the same address twice. The guest kernel may report two address collisions with error `-16`. The first client must stay registered. The test releases the last client before unloading the module, which also provides the adapter. A current console must include one `statusbus` result between the shutdown check and `rxstorage`. The physical masters remain disabled in the RAM image.

The [status reader](gpon/uf_status_read.h) handles transient RTNL contention during address changes. It retries only an initial `read` returning `EBUSY`, up to ten attempts spaced 10 ms apart. Partial records, extra lines, open failures and all other errors stop the read. The [host and MIPS regression](../tests/driver/test_guest_status.c) exercises the retry limit and rejects partial observations. Commands, writes, preflight and loopback operations are never retried.

The [diskless guest](../tests/vm/guest_status.h) uses this reader for a fixed list of ONU status files. In the candidate and router images, `uf-lease status` reads `onu_binding`, `onu_guard`, `onu_handoffs` and `onu_binding` again on `pon0`. It publishes three complete lines only when the two binding records match byte for byte. The supervisor also checks the generation in the handoff list.

Run as an ordinary user with `qemu-system-x86_64`, `qemu-mips-static`, GNU cpio, iproute2, kmod, a C compiler, the OpenSSL development headers and libraries, and a readable x86-64 Linux kernel with matching build headers. It uses `/boot/vmlinuz-$(uname -r)` and `/lib/modules/$(uname -r)/build` by default. Set `UF_GUEST_KERNEL` to another installed kernel release if needed. The guest kernel needs module loading, regmap, the built-in I²C core (`CONFIG_I2C=y`), IRQ simulation (`CONFIG_IRQ_SIM=y`), IPv4, network namespaces, 802.1Q, Linux bridges and dummy Ethernet devices. For modular networking support the builder uses `modprobe --show-depends` to package the dependencies in the guest. The MIPS shell runs the image's VLAN worker. An x86-64 copy of `ip` handles the guest kernel's native-endian VLAN netlink attributes.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" python3 -B tests/vm/test_vm.py
```

Add `--recoveries qemu.zip` to save the four verified v4 records in a new archive. Each JSON member contains the simulated OLT profile, binding and controller counters plus the four VLAN 600 snapshots. The archive omits the console log. The command refuses to replace an existing file. After extracting it, compare a record with `python3 -B openwrt/offline.py --recovery <file> --json`. For the complete archive run `python3 -B openwrt/offline.py --qemu-series qemu.zip`. This checks the four v4 records in order and compares the controller, interface and counter history across recoveries. The current virtual GEM reader supplies matching observations. A record with unknown encryption still exits with status 1.

Expect errors for an unset serial, attempts to open without a usable service, an address conflict and a loopback request during active traffic. The first session checks both explicit grant responses. The second uses another serial, a simulated interrupt and the built-in automatic PLOAM transport. It checks the six-word slot and both ONU-ID registers, rejects explicit grants and exercises 25 failure cases, including loss of the TX inhibit during the serial slot and ONU-ID assignment. A virtual SMBus adapter also tests the RTL8290 status client, bus failures and a changed calibration between attach and start. It verifies Ethernet and VLAN frames through `pon0`, rejects the wrong stream and blocks TX after a simulated service expires.

The [shared RX fixture](../tests/vm/guest_ingress.h) submits the guest peer's Ethernet traffic through a separate NAPI poller and 64 simulated in-band descriptors. It leaves one slot empty during a change of grant with an unchanged SID and VLAN. The other positions include a copper frame and two descriptors with corrupt address or end marker. The device completes the empty slot under the new grant. The host checks for 60 stale PON frames during the ring test and two fresh deliveries including one after wrap. Each of four outages has one inactive probe, one frame built while the old generation was active and completed after withdrawal, and two copper frames. The guest queues the late frame and the second copper frame while the poller is paused. After reactivation the poller must discard the old PON frame and pass the copper frame to the normal Ethernet path. This brings the stale count to 64. It measures handoff to the guest stack, without a physical switch or LAN peer. Additional packet tests exercise a lower-device injection, a management trap, a missing CPU destination, a reserve buffer and an oversized native frame.

The [data TX fixture](../tests/vm/guest_data.h) fills seven Ethernet slots, completes a management reply behind them and reuses SID 87 and VLAN 600 with an old TX still pending. It checks the retry limit and a successful replacement, a failed TX command, an altered DMA address and two deadline failures. One deadline expires behind a copper frame during service verification, the other before reclaim. The host checks five `uf-gpon data` snapshots including the initial association and final detach.

The [DMA fixture](../tests/vm/guest_dma.h) exercises the Linux buffer mapping and descriptor code used by the MIPS GMAC driver. It simulates RX metadata and TX completion on a guest root device. Look for `Guest verified mixed Ethernet and OMCI DMA mapping` and `Guest verified OMCI DMA RX budget`. The latter covers the dedicated management ring and a service change with a pending request.

The [lane fixture](../tests/vm/guest_lane.h) verifies supply feedback and the guarded reset sequence on a synthetic register bus. Look for `Guest verified IRQ preflight shutdown` after the test blocks reattachment following an uncertain power-off. The guest also checks CPU–PON isolation, RX publication and retirement, counter wrap and loss of progress, LOS, LOF and LOM.

A second simulated Linux IRQ drives the GMAC management poller. Look for `Guest verified simultaneous GMAC and LAN IRQs` after checks for unrelated traffic, a shared interrupt, a completion at unmask with and without a latch, five source faults and NAPI saturation. Only Ethernet has a physical interrupt binding on this board.

The test inventory enables [extended OMCI](gpon/README.md#extended-messages-and-recovery). Look for `Guest verified extended OMCI over DMA` after a 1,980-byte request, a retry and a damaged frame. The `Guest verified bounded reservation retries` check covers recovery, exhaustion and withdrawal during backoff. The `Guest verified GMAC RX preparation` check includes a read of the same service attribute that LuCI uses, before and after detach.

The `Guest verified GMAC TX stop and wake` check covers the shared TX port. The guest simulates a failed TX poll command after descriptor publication, checks late completion and then brings the conduit down. The MIPS build checks the controller and GMAC objects for the corresponding calls and definitions.

Two independent Linux IP stacks exchange UDP and TCP payloads over `pon0`, `pon0.600` and the learned `pon0.303`. The test also checks the VLAN worker before and after replacing the service. Look for `Guest pon0.600 IP passed` eight times, `Guest pon0.303 IP passed`, `Guest verified VLAN learning` and `UF_ONU_VM_OK`. The third and fourth VLAN 600 runs surround an O5 signal loss and a new activation. The guest reuses OMCI transaction IDs, provisions the service again and rejects a late TX completion, an old RX request and a stale stream offer. Look for `Guest verified O5 recovery after LOS`. The fifth run requires a new generation after an illegal change to the encryption observation, a wrong RX decoder at publication and a changed TX GEM on refresh. The sixth verifies a new session after losing independent supply confirmation during O5 with outstanding DMA. The seventh follows a failed isolation audit and a fresh grant. Its supervision deadline expires with data and management DMA pending. The eighth tests a fresh grant after that outage. A final GEM readback fault exercises watchdog shutdown. The host checks eight `uf-gpon binding` captures against the provisioned service and verifies matching clear-service observations on all recovered grants. The guest has no external network connection.

The [DHCP fixture](../tests/vm/guest_dhcp.h) runs the verified image's MIPS BusyBox `udhcpc` on `pon0.600`. The peer in another guest namespace serves a different IPv4 address in each of eight rounds. It checks the transaction ID, client MAC, selected server and requested address. A guest-only callback passes the lease to the native test, which configures the address and a temporary route through the advertised gateway to the advertised DNS resolver. For the four forced failures the route stays installed until the VLAN closes. A new socket must lose the route even while the previous IPv4 address remains. The fixture deletes just its own address and checks the interface again. Look for `Verified eight MIPS DHCP leases`. The board configuration leaves the WAN disabled.

The [lease timer test](../tests/vm/guest_lease_timer.h) also keeps a client alive within the first grant. It checks the first unicast renewal and a replacement DNS resolver. The server then stops responding until the advertised 32-second lease has elapsed. The guest validates unicast and broadcast retries and checks the client's deconfiguration event separately from the nominal expiry. The guest removes its test route and address at deconfiguration and checks again for an empty, connected VLAN at expiry. The same client acquires a new address, checks DNS and explicitly releases it. This adds roughly a minute to the test.

The next OMCI service change leaves two test IPv4 addresses on VLAN 600. Both remain after the driver closes the interface. Reopening must fail twice, first with both addresses and then with one still present. Removing the last one lets the guest configure a new static address before opening the interface. The guest separately checks native traffic and VIDs 0, 202, 303 and 4083, an unrelated peer using VID 303 and the replacement of a blocked device. Look for `Verified IPv4 block across OMCI replacement`.

The [VLAN fixture](../tests/vm/guest_vlan.h) models the 4,096 hardware words separately from the LAN view. It checks port settings, all 20 table accesses in a four-row installation, a write with no effect, a lost completion and a row that changed owners. The MIPS build checks that the DSA sync path consults the active PON grant. The guest exercises the common transaction code on an in-memory bus. Only the compiled MIPS adapter calls the switch table API.

The guest compares a regular bridge port with the PON parent and a customer VLAN. It attempts reserved, provider and stacked VLAN links before granting service. The IP tests leave TCP and UDP sockets open while the guest injects four separate failures involving signal, supply feedback, switch isolation and supervision expiry. Each case checks that the VLAN goes down, UDP forwarding stops in both directions and a new socket has no route to the peer. The application closes both failed TCP sockets with zero linger after each forced loss to avoid a pending FIN on a later service. Later openings test fresh traffic on the same VID and TCP ports without address reuse. The MIPS suite also runs the VLAN worker tests with the image's BusyBox shell.

The guest fills the OMCI queue, leaves a full RX ring behind it and completes a request out of order across a second provisioning change. Two more requests arrive without a delivered interrupt. The periodic watchdog recovers both without acknowledging the LAN event. The host checks four snapshots from `uf-gpon dma` across activation, faults and detach. Look for `Verified DMA backpressure, nine stale descriptors, two lost IRQs and two RX deadlines.`

The [queue routes](gpon/README.md#authorized-queue-routes) bind OMCI queue references, stream assignments and the complete VLAN policy as a unit. To check the [synthetic example](examples/queues.json) against an OLT record and a single ONU snapshot, use `python3 -B openwrt/offline.py --olt openwrt/examples/olt.json --onu openwrt/examples/onu.status --queues openwrt/examples/queues.json`. Add `--wan openwrt/examples/wan.status` to include IPv4. The v3 queue trace includes two engine idle indicators in addition to both gates. A busy direction blocks programming, publication and release while gated. A v2 trace can still establish the order and gate states but cannot confirm that earlier work has drained.

The [management grant tests](../tests/vm/guest_activation.h) use separate O5 sessions to inject 25 faults at two points in Configure_Port-ID. They require zero ACKs before enqueue and exactly one if the fault lands after enqueue. In both cases the gate must stay closed. Another session expires after word three. Fifteen sessions cover faults at gate opening and eleven exercise live failures, including a disagreement between the management reply count and shared TX occupancy. Four further sessions change the RX base, count, stride or shift during processing of a Set request. Two fail before the MIB changes and two after the change but before reply submission. All four suppress the reply and stop the channel. The 87 automatic O5 entries include these 81 failure trials. Six failures occur after RX opens but before TX admission completes. Four more exercise upstream feedback and shutdown during service. Two keep the claim until independent idle observations resolve the stop. The [DMA test](../tests/vm/guest_dma.h) also flips each of 159 bits after publication on separate management and data descriptors. It checks OWN before every return and checks an unmodified descriptor for each path. The controller now requires the owner to read the actual management admission, interrupt mask and engine idle state separately from the commands. The O5 count alone does not establish a working OMCC or an Ethernet service.

After building, run `UF_QEMU_MIPS="$PWD/work/emulation/usr/bin/qemu-mips-static" python3 -B tests/driver/test_shared.py` from the repository root. The [register test](../tests/driver/test_shared.c) compiles the GMAC reader from the MIPS build and the shared-ring check for both the host and MIPS. It substitutes a register array for the bus. The same command runs [queue selection](../tests/driver/test_core.c), [service teardown](../tests/driver/test_release.c), [RX retirement](../tests/driver/test_omcc_ring.c) and [TX completion checks](../tests/driver/test_omcc_tx.c) on both architectures. The TX tests compile the pending-reply and descriptor checks from the driver, with a CPU-only model for socket-buffer length. The teardown harness uses the MIPS build source with memory-only callbacks to check that failed stop confirmation retains the CAM and VLAN entries. The RAM image provides `uf-gpon gmac` for a read-only comparison with the running driver.

The activation tests inject elapsed deadlines during serial staging, while awaiting the next OLT message and around MAC updates. They check the switch and GTC masks, withhold three GPON interrupts through automatic O5 entry and deliver the delayed interrupts after watchdog processing. The host checks four `uf-gpon gtc` snapshots and the guest verifies that only one FIFO dequeue occurred at each step.

Before activating management receive, the [guest](../tests/vm/fixture.c) tests 192 shared register failures across the three checks leading up to NAPI attachment. Eleven additional cases inject a pending interrupt, a read error, a non-boolean pending value or early descriptor completion. The guest also delivers a simultaneous Ethernet interrupt with management pending at each of the three checks. Only the Ethernet source may be acknowledged. No board interrupt is used.

The [startup fault matrix](../tests/vm/fixture.c) corrupts or omits individual GMAC readings and injects both negative and unexpected positive return codes. It covers all eight fields in both passes at three stages, for 192 startup refusals before O2. Seven separate cases check that a changed management RX ring, occupied RX ring or poller, and stale data or management TX bindings and transfers prevent reset without reclaiming those resources. During each of the four live outages the [virtual supply](../tests/vm/guest_lane.h) must see admission closed, the management IRQ masked and the poller still attached at cutoff. This checks ordering in the driver. The actual cutoff latency and electrical interlock still require measurement.

Three invalid timing settings stop attachment before any power request. Four injected faults exercise the final inhibit check before power, loss of supply feedback, startup expiry and loss of inhibition before profile staging. The [host and MIPS supply tests](../tests/driver/test_supply.c) use a deterministic clock for 28 settling scenarios and 28 shutdown scenarios per architecture. The [protection trace](examples/protection.json) uses independent synthetic times to exercise the offline comparison. Its seven trials record both power-off readings and separate reaction time from the controller's shutdown interval.

The optional [lane adapter](gpon/rtl9607c_lane.c) rechecks the controller's supply and inhibit feedback during the simulated reset. It requires fresh observations and bounds every phase by the original startup deadline. The [guest](../tests/vm/guest_lane.h) must reject seven faults after each of the three writes and at the final sample, plus a completed reset outside O2. The passive RAM kernel excludes both the adapter and the writer. Electrical lock sensing, exclusive physical lane ownership and board timing still need qualification.

The optional [receiver check](gpon/rtl9607c_receiver.c) compares the board's independent reference, lock, signal, module alarm and inhibit feedback with two samples of the lane, MAC, raw signal fields and burst settings. The [guest](../tests/vm/guest_activation.h) verifies that qualification leaves interrupt history intact. A separate test injects each transient LOS, LOF and LOM with and without IRQ delivery. The dispatcher must preserve the simultaneous LAN latch in all six cases. Both local suites exercise the [receiver](../tests/driver/test_receiver.c) and [reset](../tests/driver/test_lane.c) using RAM inputs, without a kernel build.

The [optional calibration adapter](gpon/rtl8290_calibration.h) binds a qualified volatile layout to the status client's target before attaching the controller. The [guest](../tests/vm/guest_calibration.h) uses a synthetic mapping with eight spans. It checks all 640 bytes and the untouched portions of the four windows, including after the lane reset. The final `calmap=v1` record confirms 14 injected faults and cleanup after shutdown. A new run requires this record. Historical captures from before that check can still reproduce their earlier outputs. See the [owner contract](gpon/README.md#optional-volatile-calibration-adapter) for the scope and remaining board requirements.

The guest also drives the delayed worker before an IRQ exists. It checks expiration during profile transfer, while waiting for a start and on the start path itself. The 24 post-reset fault cases include four optical banks, eight SMBus errors, isolation, timeout, loss of TX inhibition, five port settings, a foreign membership in row 4095, an indirect read error, expiry halfway through the VLAN table and IRQ polarity drift. Two O2 checks expire the session deadline before and during a supervision pass. In O5 the guest holds RTNL and verifies rejection of new data and OMCC requests before the worker can run. The host checks the fault log from `uf-gpon guard` through O2, O5, recovery and a final failed shutdown. Look for `Verified first fault, phase, trip counts and persistent restart block.` The restart block lasts for the lifetime of this controller.

For each simulated failure the guest records the binding, protection state, GTC events and both management and data DMA counters before, during and after withdrawal. The host checks all four sequences with the [offline comparison](offline.py). The v4 record links each outage to its preceding DHCP grant and the next one. It checks the same VLAN interface while active, withdrawn, paused after cleanup and active again. In both v3 and v4 a revoked data descriptor remains outstanding during each simulated fault. The host checks that the descriptor was discarded before new traffic. A probe during each outage must increment the inactive counter, and accepted RX frames must stay constant between the outage and the quiet post-activation sample. The checker still accepts v2 without data RX counters and v1 without either data counter group. Each active capture must agree with a separate synthetic GEM observation. The guest exercises 15 readback failures at each of four points, missing reader behavior and a live state change. Its [optional reader](gpon/rtl9607c_gem.h) checks a pair of independent, timed observations against the reserved queues and the direct RX and TX associations. The guest also tests 38 faults on a published route. The passive image has no board source for this indication.

The guest moves a separate Ethernet peer, `uflan0`, into a fresh network namespace for each LAN test. It sends UDP payloads to `ufpeer0` through the shared receive ring. The reverse path uses a simulated Ethernet link in the [guest module](../tests/vm/fixture.c). Each application checks the contents and sizes of eight datagrams in each direction, alternating 64 and 1,472 bytes. The guest checks for queued duplicates and requires unchanged PON ingress counters and binding. It runs this sequence before each fault, during withdrawal and after recovery. These are discrete application samples. They do not cover continuous availability, the switch's physical ports or the hardware transmit engine.

The [IP test](../tests/vm/ip.c) checks both sides of the IPv4 MTU boundary with fragmentation disabled. It adds a temporary host route, resolves a synthetic DNS question through the peer, removes the route and checks management isolation. Each run also echoes 32 marked UDP datagrams of 1,024 bytes and times the delivery of 32,768 TCP payload bytes in each direction. The host checks the path order, counts, RTT percentiles and transfer times. The measurements reflect guest scheduling and two virtual network stacks. They cannot establish physical link performance. The packet tests validate VLAN admission on both RX and TX, including rejection of stacked tags.

The v5 endpoint export adds three TCP_INFO snapshots per socket, represented as two sets of deltas on each path. [TCP accounting](gpon/tcp_history.py) checks the unique bytes sent, acknowledged and received, the retransmissions and the data and control segment counts from both ends. It matches the times to the application loads and the interface totals to DMA. The CSV contains 44 rows with the generation, phase and direction. Use the [recorded example](../tests/data/tcp-endpoints.log) to check units. The guest has a 1500-byte IPv4 MTU and compares segment counts on a path without aggregation. The command rejects exports v1 to v4, which do not have these counters.

The [optional driver patch](gpon/onu-management.patch) filters outer IPv4 and Ethernet/IPv4 ARP traffic to and from the dedicated 192.168.58.0/24 management network on the PON service. It assumes a disjoint service subnet. It runs in the test module and the IPoE candidate, and builds in the separate MIPS board object. The recorded RAM image remains unchanged. The guest checks 120 synthetic frames in memory, including non-linear buffers, native frames and both inline and metadata VLAN tags. This test does not address IPv6, tunnels or physical switch isolation.

The guest runs the image's MIPS px5g and uhttpd with an ephemeral test certificate. The [client](../tests/vm/guest_https.h) connects from a separate namespace to 192.168.58.1 over the emulated copper port. It verifies the local certificate and the test name `uf-wifi-ram`, then checks the static LuCI page against the packaged bytes. It uses no CGI, login or external DNS. The pinned px5g emitted a 16-byte address for the original IPv4 SAN. IP identity verification failed and remains an open issue for that image. The v6 timings include namespace setup, UDP and the complete HTTPS check.

## 3. Prepare a bench session

**Keep the fiber disconnected.** Use only a verified board revision, a previously validated UART connection and the original power supply. Do not power the board from the USB serial adapter or handle an exposed board while it is energized. This project does not establish the electrical state of the optical transmitter.

The USB serial adapter must have a stable symlink under `/dev/serial/by-id/` pointing to a `ttyUSB` character device. Set `UF_SERIAL` to the full symlink path of the verified adapter. The loader needs exclusive serial access, `fuser` and the `sb` command from lrzsz. The console uses 115200 baud, 8N1 and no flow control.

For an interactive terminal on Linux, install pySerial and run `python3 scripts/console.py` from the repository root with one CP2102 attached. It uses UTF-8, filters ANSI control sequences and marks decoding failures with `[RX error]`. Opening the terminal sends no keystrokes. It does not identify the attached board. Exit with Ctrl+] before using a loader or USB helper.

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
- Add `--ethernet` only with a single direct Ethernet cable to the PC and `UF_NIC` set to that dedicated interface. The test checks the learned port and IPv6 link-local addresses before sending three local pings. It compares both endpoints’ interface indices, carrier transitions and packet, error and drop counters across the interval. The interval includes other local traffic. No addresses, DHCP settings or routes are changed. With `--save`, the report keeps Ethernet counters and the test outcome separately from the optical status, even when the local exchange fails. `python3 -B openwrt/offline.py --ports lan1.json lan2.json lan3.json lan4.json` checks saved reports for distinct ports, matching image, stable link masks and complete local exchanges.
- Omit `--live` from the feature inventory to inspect only the image on the host.

To compare clock settings and transmitter controls without driving the pins, run `python3 -B openwrt/gpon/controls.py --digital --save` on the host. It compares three settings with the arguments found in both factory startup routines. The [clock and transmitter checks](gpon/README.md#clock-and-transmitter-checks) explain how to interpret differences. A successful digital read cannot establish GPON clock lock or optical power.

### GPON serial and MAC

Use the [native ONU driver](gpon/README.md#native-onu-identity) at the OpenWrt board console with the fiber disconnected, Wi-Fi off and terminal logging disabled. It has no stock firmware dependency.

```sh
uf-gpon identity set
uf-gpon identity status
uf-gpon identity test
```

The prompts take the assigned ONU serial first and the `pon0` MAC second. Add `serial` or `mac` after `set` to change just one. Use `uf-gpon identity restore` to return to the boot defaults. Console edits are staged in RAM. On this installed bench unit, save from the PC with `python3 -B openwrt/gpon/native_id.py save` or use the [persistent editor](../docs/bench/BENCH-GUIDE.md). The test simulates serial assignment and ranging while the link stays down.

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
