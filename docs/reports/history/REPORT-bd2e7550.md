# UF-WIFI rev. A · Data queues, traffic and recovery

**RAM bd2e7550 · 22 December 2026** · [Backlog](../../planning/BACKLOG.md) · [Roadmap](../../planning/ROADMAP.md) · [Readiness matrices](../../bench/PREPARATION.md)

The new MIPS image requires a correspondence between the OMCI provisioning, the scheduler flows and the VLAN list. It checks the state of the queues at the opening, use and withdrawal of each generation. **The controller does not yet have a physical scheduler associated on the board.** The test routes are exclusive to the virtual machine. Keep the fiber disconnected.

The round used the PC, MIPS emulation and a virtual machine without an external connection. There was no access to the physical serial port, the flash or a real OLT. The last known installed image is `9c457380`. The previous version tested in RAM on the board was `fc70664e`, with the optical lane off. There was no physical test of this new image.

## What changed

| Stage | Driver behavior | Evidence |
| --- | --- | --- |
| Association | The [controller](../../../openwrt/gpon/rtl9607c_controller.c) requires routes from the queue owner and an independent read function. It rejects duplicate keys and the use of the management SID for data. | Table tests with no routes, missing reader, collisions, out-of-range fields and ambiguous combinations. |
| Selection | The [selector](../../../openwrt/gpon/rtl9607c_data.h) cross-references T-CONT, GEM CTP, queues, traffic descriptors, SIDs and the complete VLAN grant, including the untagged permission. The route determines the physical slot and the traffic type. | Four out-of-profile offers were rejected without replacing the grant in force. |
| Reservation | The [ONU driver](../../../openwrt/gpon/rtl9607c_onu.c) requires the same switch register map, the authorized slot and traffic type. It checks that the queues are closed before the first CAM operation and before publishing. | Three mismatched reservations generated no CAM commands. Read failures in the first check also left the table intact. |
| Use | After publishing and during the service check, both directions must be open and bound to the same session, revision and generation. | The [guest](../../../openwrt/gpon/vm/fixture.c) injected 19 failures at each of four points. The 76 attempts were rejected, without reactivating the closed generation. |
| Withdrawal | The reservation remains valid until the stop is confirmed. An inconclusive read or a queue still open after the stop prevents removing the VLAN and CAM entries. | The [withdrawal test](../../../openwrt/gpon/test_release.c) ran 19 cases on each architecture, with read, shutdown and removal failures. |
| Check on the PC | The [queue comparator](../../../openwrt/queue_routes.py) takes `--filas` together with `--olt` and `--onu`. The additional WAN comparison is optional. | The three routes of the [example](../../../openwrt/gpon/exemplo-filas.json) matched the C declarations of the [virtual device](../../../openwrt/gpon/vm/tables.h). The fictitious read selected the second route. |

Observation of the queues is separate from observation of the GEM state. The T-CONT slot is shared with management only for the implicit allocation in automatic mode. The data flow cannot occupy the management SID. A new OMCI configuration may arrive while the previous route is ending. The model keeps the new configuration separate from the previous reservation until release.

## Local validation

| Environment | Result |
| --- | --- |
| MIPS image | Identical rebuild with `openwrt/build.sh --recheck`. Kernel of 9,265,664 bytes, 459 entries in the initramfs and DTB of 9,511 bytes. The inherited `unit_address_vs_reg` warning on `/soc` persists. |
| PC | Full suite with 238 tests and fast one with 216. Both include cases in common. |
| PC and emulated MIPS | On each architecture, the [selector test](../../../openwrt/gpon/test_core.c) went through 16,384 SID pairs with two valid combinations in its test table. It checked 4,096 VLAN IDs with and without native traffic, plus the 32 traffic type values. |
| Shared rings | The [cross test](../../../openwrt/gpon/test_shared.py) covered 1,024 RX descriptors, 2,048 TX, the 32-bit limit and the 256 individual bit changes. On both architectures, 97 changes affected the checked fields and 159 fell outside the masks. |
| MIPS on isolated network | 38 Wi-Fi, GPON, VLAN and LuCI tests. The virtual bridge delivered 480 frames over 20 paths and 1,920 in the two simultaneous matrices. The PON remained separate. |
| QEMU | 51 automatic entries into O5, of which 45 belong to the management channel failure tests. The GEM observation test rejected another 45 failures. The 76 queue cases were exercised per data generation. These counts describe different events. |
| Guest network | Two full runs with eleven rounds each. Each run completed eight DHCP leases on VLAN 600, 14 DNS queries, 352 UDP echoes and four resumptions. The traffic section details the first expanded run. |
| Kit | Two identical generations, with 62 files. Manifest checked after extraction. The kit allows traffic to be checked with or without the recovery ZIP. |

### OMCI operations checked on the PC and on MIPS

The [order comparator](../../../openwrt/omci_profile.py) starts from a MIB without dynamic objects. The [sequence test](../../../openwrt/gpon/test_sequence.py) sends the five fields of each request to the [C adapter](../../../openwrt/gpon/test_omci_sequence.h). The adapter uses fixed lab values and calls the same [frame handler](../../../openwrt/gpon/rtl9607c_channel.h) as the driver. Each request is sent again with the same transaction identifier. The test requires the same response and checks that the repetition preserves the revision, the MIB state and the number of changes.

The [short example](../../../openwrt/gpon/exemplo-perfil-omci.json) requested one of the ten rows available in the baseline MIB. The [full sequence](../../../openwrt/gpon/exemplo-sequencia-omci.json) went through the following steps on both architectures.

| Requests | Operation and classes | Result in the C test | MIB counter |
| --- | --- | --- | --- |
| 1–11 | Baseline Upload and Upload Next on class 2 | All ten rows returned with the expected instances and masks | 0 |
| 12–17 | Get on classes 5, 7, 256, 257 and 263 | Two software instances and baseline and extended reads | 0 |
| 18–21 | Set on 262, Create on 268, 272 and 266 | T-CONT, GEM CTP, GAL and Ethernet interworking configured in the model | 1 → 4 |
| 22–25 | Extended Get on 266, 268, 272 and 262 | Instances present and masks confirmed | 4 |
| 26–37 | Extended Upload and Upload Next on class 2 | Eleven rows, including the three created entities | 4 |
| 38–40 | Delete on 266, 272 and 268 | Interworking removed before the referenced objects | 5 → 7 |
| 41–42 | Baseline MIB Reset and extended Get on class 2 | Configuration removed and counter reread | 0 |

Each architecture also ran six creation orders, six removal orders and a series with incomplete reads, format changes, changes during the read and requests repeated as new transactions. There were ten expected rejections in the order tests and ten in the additional series. The table synchronization values belong to the artificial data in C. The kit tool analyzes the order, the existence of the objects and the frozen list of rows. A mask on its own does not tell which value was written. The physical inventory and interoperability are still pending.

### Traffic measurements in the guest

The [capture included in the kit](../../../openwrt/gpon/exemplo-trafego.json) contains the reads of one full run. Each round used two isolated IPv4 stacks. The [test program](../../../openwrt/gpon/vm/ip.c) verified the IPv4 MTU of 1,500 bytes in both directions. With fragmentation prohibited, 1,472 UDP payload bytes arrived and 1,473 were rejected locally. All 32 echoes of 1,024 bytes per round came back intact.

The [simultaneous test](../../../openwrt/gpon/vm/guest_path.h) enqueued both directions before reading either one. Each side received 16 blocks of 8,192 TCP bytes and 32 UDP datagrams with 26,624 payload bytes in total. Both tests used run, direction and sequence markers. The table shows the rate per direction over the common interval, in Mbit/s. The TX and RX columns count completed descriptors and frames accepted by the GMAC during the whole window, including network control. The counters indicated no new discards or failures in these windows.

| Nº | Interface | Generation | TX/RX | RTT p50/p95 in ms | Separate TCP ↑/↓ | Simultaneous TCP | Simultaneous UDP |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 9 | 221/241 | 0,043/0,121 | 22,902/197,221 | 138.396 | 83.005 |
| 2 | `pon0.600` | 9 | 221/245 | 0,046/0,190 | 157,595/213,148 | 141.458 | 104.089 |
| 3 | `pon0.303` | 9 | 221/221 | 0,046/0,111 | 179,782/241,137 | 155.612 | 102.897 |
| 4 | `pon0.600` | 10 | 221/245 | 0,049/0,110 | 16,720/151,690 | 137.088 | 18.311 |
| 5 | `pon0` | 10 | 221/221 | 0,043/0,082 | 187,580/219,450 | 134.902 | 106.329 |
| 6 | `pon0.600` | 11 | 221/220 | 0,048/0,173 | 27,326/179,218 | 84.708 | 19.146 |
| 7 | `pon0.600` | 12 | 221/220 | 0,046/0,102 | 73,309/181,155 | 101.232 | 55.076 |
| 8 | `pon0.600` | 151 | 221/220 | 0,052/0,223 | 159,472/207,628 | 141.654 | 17.381 |
| 9 | `pon0.600` | 152 | 221/220 | 0,047/0,103 | 32,971/172,452 | 100.213 | 14.352 |
| 10 | `pon0.600` | 153 | 249/220 | 0,050/0,126 | 26,231/181,962 | 123.047 | 21.598 |
| 11 | `pon0.600` | 154 | 256/232 | 0,053/0,132 | 144,538/213,968 | 84.282 | 33.439 |

Considering only the transfer durations, sequential TCP reached 43.549 Mbit/s upstream and 193.177 downstream. The simultaneous load reached 116.845 Mbit/s per direction in TCP and 29.794 in UDP. Performance depends on the load and on the virtual machine's scheduling. These values do not estimate the capacity of the fiber.

The DNS client used a new name per query, without pinning the device or the source. The test confirmed the IPv4 chosen by the kernel, the sender observed by the peer and the interface index received via `IP_PKTINFO`. There were 11 queries in the rounds and three in the timed DHCP test. The isolated peer had no route to the administration address. The test does not demonstrate external access or LuCI isolation on a real OLT.

### Virtual bridge resumption

The [bridge test](../../../openwrt/test_bridge.py) used four virtual copper ports, one Ethernet pair in place of the AP and a separate PON. Each of the ten pairs exchanged 48 frames per direction, with 32,768 bytes of Ethernet payload, before and after the drops. The two matrices totaled 1,920 frames. The sequential matrix of 480 frames and the five pairs of return probes are separate counts. The test detected no improper copies and no DHCP lease on the PON.

In the final repetition, the clock started from the request to reopen each port. The table shows cumulative times in milliseconds. They include the creation of the test processes and the wait for the DHCP response. The AP was represented by Ethernet and the radio was left out of the test.

| Virtual pair | Forwarding | Same IPv4 obtained via DHCP | First exchange of 1,514 bytes per direction |
| --- | ---: | ---: | ---: |
| `lan1` | 4.915 | 23.463 | 23.551 |
| `lan2` | 5.231 | 31.226 | 31.306 |
| `lan3` | 4.959 | 35.445 | 35.534 |
| `lan4` | 4.853 | 78.248 | 78.341 |
| `ap0` | 4.833 | 34.541 | 34.605 |

### Failures found and repetitions

The first guest run stopped during the WAN read. The attribute returned `EBUSY`, consistent with contention for the RTNL lock. The [test reader](../../../openwrt/gpon/vm/guest_dhcp.h) now reopens the attribute up to ten times, with 10 ms between attempts, only for this initial failure. The [local test](../../../openwrt/gpon/test_monitor.py) reproduced immediate success, transient and persistent busy state, input/output error, and empty, incomplete and contradictory responses. The new full QEMU run ended with `UF_ONU_VM_OK`.

One run of the suites was interrupted because the script was changed while the shell was still reading it. The syntax was checked with `bash -n`. The totals above belong to the full repetition, with the script already stable.

### Recoveries verified individually and in sequence

| Simulated failure | Session | Generation | TX pending at failure | RX discarded without service |
| --- | --- | --- | --- | --- |
| Signal | 108 → 109 | 11 → 12 | 1 | 1 |
| Power confirmation | 109 → 110 | 151 → 152 | 1 | 1 |
| Switch isolation | 110 → 111 | 152 → 153 | 1 | 1 |
| Supervision deadline | 111 → 112 | 153 → 154 | 1 | 1 |

Between the first and the second drop, session 109 went through 139 generation changes. There were 12 service and DMA cases, 48 GEM state cases and 79 queue and reservation cases. The four offers rejected before the route change did not consume a generation. On each drop, the model blocked the use of the residual IPv4 address. The eight GEM observations at the ends of each test matched the simulated service in clear mode. The power confirmation failure is not equivalent to cutting the board's power.

The starting instant is the failure request inside the guest. Closing corresponds to the first confirmation of the interface being down. Resumption ends when the two stacks again exchange datagrams with 1,472 payload bytes after the new simulated registration. This interval includes the script's wait, the isolation check, provisioning and DHCP.

| Event | Rounds | Closing in ms | Resumption in s |
| --- | --- | ---: | ---: |
| Signal | 6 → 7 | 2.812 | 9.836 |
| Power | 8 → 9 | 1.937 | 9.889 |
| Isolation | 9 → 10 | 1.876 | 12.046 |
| Supervision deadline | 10 → 11 | 2.026 | 9.619 |

The two expanded runs ended with `UF_ONU_VM_OK`. The [checker](../../../openwrt/offline.py) accepted each original pair of files. When the ZIPs were swapped, it rejected both combinations because of mismatched SHA-256 and counters. The counter check also rejected the test copies whose hash had been adjusted. Follow the first run with `python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-bd2e7550.zip`. The PC and guest files changed without altering the RAM image.

## Artifacts

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` in this version's kit | 4134135 | `cf0a468cd7e3a7bedeee06c5120ae127cad4dd5806a59281a81a1c7b8b683d57` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-bd2e7550.zip` | 4267015 | `aee5bb64f4ae7be6299ba00c765e4bf60f802befcf113660caf265c563f5306c` |
| `artifacts/QEMU-bd2e7550.zip` | 10966 | `7cccd91408be8ddd085036200f5e97b3db84c03ad25e120e3ea612f048619071` |
| [gpon/exemplo-trafego.json](../../../openwrt/gpon/exemplo-trafego.json) | 19598 | `7fa896be7d5b567844dbf07589c4d957ce53cbb4c9325b793caa092f7b6b5699` |

The SHA-256 of the kernel notes is `fe05b9c7fef19250a6faf931917e3c3237c8c0b52ee1f44f550f3543645e235e`. To check the version in the project tree, use `python3 -B scripts/check_backlog.py --artefatos`. The [guide](../../bench/BENCH-GUIDE.md) describes the comparison in the extracted kit.

## Coverage by item

All items have evidence of preparation or local testing. **The 29 physical criteria are still open.** Still missing are the revision and measured signals of the transceiver, the physical driving of the lane, the board's queues and scheduler, the authorized OLT and the service measurements.

| Item | Evidence from this round |
| --- | --- |
| [GPON-01](../../planning/BACKLOG.md#gpon-01) | PC · Diagnostic with a simulated adapter distinguished permission denied, port busy and missing tool. No real port was queried. |
| [GPON-02](../../planning/BACKLOG.md#gpon-02) | PC · The reader kept the invalid byte warning and the prompt in test data. |
| [GPON-03](../../planning/BACKLOG.md#gpon-03) | PC · Identical rebuild and CRC of the RAM load checked by simulation. |
| [GPON-04](../../planning/BACKLOG.md#gpon-04) | PC · 23 register regions, GMAC0 route to CPU 9, GPIO, radio and configuration without MTD checked in the image. |
| [GPON-05](../../planning/BACKLOG.md#gpon-05) | PC and emulated MIPS · Three simulated reads, eight selector combinations and LuCI texts checked. Boot change rejected. |
| [GPON-06](../../planning/BACKLOG.md#gpon-06) | Virtual LAN · Four LANs and one Ethernet pair for the AP recovered DHCP and traffic. The bridge delivered 480 sequential frames and 1,920 in the two simultaneous matrices. |
| [GPON-07](../../planning/BACKLOG.md#gpon-07) | PC · Fictitious records before, in RAM and after the return compared. No physical reboot. |
| [GPON-08](../../planning/BACKLOG.md#gpon-08) | Local code · Parameters of the archived script identified in check_init.py. The physical revision remains unknown. |
| [GPON-09](../../planning/BACKLOG.md#gpon-09) | QEMU · Loss of power or of inhibit and block after uncertain shutdown exercised. |
| [GPON-10](../../planning/BACKLOG.md#gpon-10) | QEMU · SMBus reads of the simulated RTL8290 and eight bus failures exercised. |
| [GPON-11](../../planning/BACKLOG.md#gpon-11) | QEMU · Power confirmation, controlled lane preparation and seven startup failures exercised. |
| [GPON-12](../../planning/BACKLOG.md#gpon-12) | PC · Fictitious power levels with a maximum error of 0.3 dB in RX and 0.2 dB in TX. Limits and LOS checked. |
| [GPON-13](../../planning/BACKLOG.md#gpon-13) | QEMU · 24 failures after reset rejected before O2. Physical reference pending. |
| [GPON-14](../../planning/BACKLOG.md#gpon-14) | CPU simulation · Clock and reset sequence with artificial controls checked. |
| [GPON-15](../../planning/BACKLOG.md#gpon-15) | QEMU · LOS, LOF and LOM alarms and five interrupt route failures exercised. |
| [GPON-16](../../planning/BACKLOG.md#gpon-16) | PC and emulated MIPS · The 97 bit changes covered by the masks were detected. QEMU exercised mixed traffic, OMCI metadata and 1,980-byte RX. |
| [GPON-17](../../planning/BACKLOG.md#gpon-17) | QEMU · 64 GMAC read failures, a missing reader and seven DMA layout errors rejected. Simultaneous interrupts, NAPI and stop simulated. |
| [GPON-18](../../planning/BACKLOG.md#gpon-18) | QEMU · Four offers outside the profile, 76 queue read failures and three incorrect reservations rejected. PC and emulated MIPS · 19 withdrawal cases per architecture. |
| [GPON-19](../../planning/BACKLOG.md#gpon-19) | PC · The three fictitious routes in the queue file matched the table in the guest's C code. Real OLT profile pending. |
| [GPON-20](../../planning/BACKLOG.md#gpon-20) | PC · Record format tested with attenuation and the ability to measure bursts declared in fictitious data. |
| [GPON-21](../../planning/BACKLOG.md#gpon-21) | QEMU · 51 entries into O5, including 45 management channel failure tests. |
| [GPON-22](../../planning/BACKLOG.md#gpon-22) | PC · Simulated request in O5, provider failure and handling without repetition tested. Real method undefined. |
| [GPON-23](../../planning/BACKLOG.md#gpon-23) | PC and emulated MIPS · The 13 and the 42 OMCI requests matched the C code. The 12 creation and withdrawal orders and the 20 expected rejections were checked per architecture. |
| [GPON-24](../../planning/BACKLOG.md#gpon-24) | PC and QEMU · Queue matching by generation, 45 GEM read failures rejected and eight virtual observations in clear mode checked. |
| [GPON-25](../../planning/BACKLOG.md#gpon-25) | QEMU · 352 of 352 UDP echoes and IPv4 MTU of 1,500 bytes. In the 11 rounds, each direction transferred 32,768 TCP bytes in sequence and 131,072 in the simultaneous test. |
| [GPON-26](../../planning/BACKLOG.md#gpon-26) | QEMU and emulated MIPS · Eight leases on VLAN 600 and 14 DNS queries with confirmed source and return interface. Old IPv4 blocked on pon0 and five VLANs. |
| [GPON-27](../../planning/BACKLOG.md#gpon-27) | QEMU · Four timed withdrawals and resumptions. Bindings, WAN and counters of the rounds matched the recovery series. The ZIP from the previous run was rejected. |
| [GPON-28](../../planning/BACKLOG.md#gpon-28) | Isolated bridge · The AP's Ethernet pair took part in 192 sequential frames and 768 in the simultaneous matrices. DHCP and traffic came back after the drop. Radio without physical testing. |
| [GPON-29](../../planning/BACKLOG.md#gpon-29) | PC · Kit of 62 files reproduced and checked. The local check cross-checked five artifacts. The 29 physical criteria are still open. |
