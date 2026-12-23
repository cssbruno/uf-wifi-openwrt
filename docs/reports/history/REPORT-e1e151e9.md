# UF-WIFI rev. A · Transceiver protection and profile application

**RAM e1e151e9 · 22 December 2026** · [Backlog](../../planning/BACKLOG.md) · [Roadmap](../../planning/ROADMAP.md) · [Readiness matrices](../../bench/PREPARATION.md)

The controller checks the I²C client before requesting power, reserves the segment while reading the indicators and requires the byte count of each step of the profile application. The tests used the PC, emulated MIPS and an x86 kernel in a virtual machine without an external network. **The two I²C masters remain disabled in the DTB. Keep the fiber disconnected.**

The last known installed image is `9c457380`. The physical test recorded for `fc70664e` found the optical lane off. There was no access to the board, the physical serial port, the flash or an OLT in this round. Still missing are the electrical identification of the revision, the translation of the blocks to the component, the independent protection signals, physical control of the lane and the integration of the queues and interrupts with the hardware.

## What changed in steps 09 to 11

| Checkpoint | Implemented behavior | Evidence from this round |
| --- | --- | --- |
| Before requesting power | The [controller](../../../openwrt/gpon/rtl9607c_controller.c) obtains references to the registered client and the corresponding adapter. It checks the address, read capability and availability of the segment without transferring data. | The [virtual adapter](../../../openwrt/gpon/vm/fixture.c) rejected a wrong address, a removed client, a bus reference supplied by the caller and an adapter without the required operation. None of these cases requested power. |
| Board route | The [MIPS code](../../../openwrt/gpon/rtl8290_profile.h) requires the master and the channel to be present, enabled and connected to each other. If the client has a node in the tree, it checks the binding, the address and the availability. | The [route test](../../../openwrt/gpon/test_optical_route.c) ran the MIPS build condition on the PC and in the emulator. Each environment rejected 30 changes in synthetic devices and properties. This check does not identify the fitted part. |
| State reads | In each group, the controller reserves the segment without waiting, reads the two indicators and repeats in reverse order. It checks the inhibit, power and deadline before each byte. It releases the segment on every exit. | Seven contentions at different points, including the initial check, and 24 invalid positive SMBus completions stopped the attempts. The test checked references, locks and the absence of a new session. |
| Application of A0, A2, A4 and APC | The return of `stage` must be 256, 256, 125 or 3 logical bytes depending on the block. A wrong count stops the sequence and invalidates the partial state. The independent readback goes through the blocks in both directions. | In the [shared test](../../../openwrt/gpon/test_profile.c), each architecture rejected 640 lower counts and four higher ones. QEMU stopped a partial application in each block before starting the readback. |
| Shutdown | The [stop](../../../openwrt/gpon/rtl9607c_rxtx.c) releases the client and adapter references even if power removal is inconclusive. A persistent shutdown failure prevents a new association. | The last query in the guest stayed at `guard=blocked last=shutdown phase=0 trips=192`. The counter includes the earlier tests of the same boot. |

The board owner remains responsible for preventing removal of the device during use. The references keep the objects alive. The operation deadline must include the adapter's internal retries. The protected path requires the inhibit and power signals to work without depending on the same bus. The [build](../../../openwrt/build.sh) checks the I²C dependencies of the objects and the direction, address and commands of the only planned SMBus operation.

### Comparison of local records

The [comparator](../../../openwrt/measurements.py) received four fictitious attempts with 30 events. The `--protecao` option checks the `guard` history, the power feedback, the declared continuous inhibit and the order of events. It uses the declared uncertainty for both ends of each interval. It identifies missing times, ambiguous intervals, a saturated counter and inconsistent failures. The example limits are invented and have no electrical validity.

```sh
python3 -B openwrt/offline.py --protecao openwrt/gpon/exemplo-protecao.json --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-e1e151e9.zip --json
python3 -B scripts/check_backlog.py --artefatos
```

## Local validation

| Environment | Result |
| --- | --- |
| Image | Local build and two identical rechecks. MIPS kernel of 9,265,664 bytes, 459 entries in the initramfs and DTB of 9,511 bytes. The inherited `unit_address_vs_reg` warning on `/soc` persists. |
| PC | 244 tests in the full suite and 222 in the fast one. Both include cases in common. The six new comparator tests exercise the 30 events, the limits, the history and the command line interface. |
| PC and emulated MIPS | The [shared test](../../../openwrt/gpon/test_shared.py) verified the optical profile, the route, the rings and the queues. It tested 97 relevant bits, 16,384 SID pairs, 4,096 VLAN IDs and 19 withdrawal cases on each architecture. |
| OMCI | The sequences of 13 and 42 requests were checked on both architectures. The larger test read the ten rows of the baseline MIB and the eleven of the extended one. The test also verified 12 operation orders, 20 expected rejections and the repetitions. |
| MIPS and isolated bridge | The 38 tests passed. The virtual interfaces delivered 480 sequential frames and 1,920 in the two simultaneous matrices. The Ethernet pair used in place of the radio measures the bridge path. |
| QEMU | The full run ended with `UF_ONU_VM_OK`. There were 39 new rejection cases in the optical protection, 51 automatic entries into O5, 45 failure cases in the management channel, 45 in the GEM state and 76 in the data queues. These are counts of distinct events in the model. |
| Kit | The two generations of the ZIP were identical. The check after extraction validated the 63 files and repeated the example comparisons. |

The first attempt stopped at the protection history check. The new cases had left `profile` as the last failure, while the script checked for the interrupt failure at the end of the group. The order of the blocks was adjusted to keep the interrupt check. The full test was repeated from boot. The times and the ZIP below belong only to the completed run.

### Retention of the management ring

The [RX ring test](../../../openwrt/gpon/test_omcc_ring.c) ran the controller's publish, readback and withdrawal functions with local memory. Both architectures went through the nine ring sizes accepted by the model, from 8 to 2,048 slots. In each slot, a simulated completion between the two reads of the ownership bit was detected. There were 4,088 late completions per architecture. The test also rejected each of the 128 one-bit changes in the configuration and the omission of each of the four fields, including when zero was expected.

After a publish failure, a read failure and a successful publish, the test tried to withdraw the ring with another owner, with receive processing still attached and with the stop unconfirmed. In the nine cases the bytes of the descriptors and buffers stayed the same and reuse was rejected. The test verified the cleanup after the stop was confirmed. This model exercises the order of the calls. Memory coherence and the behavior of the real DMA engine are still pending.

Clang ran six C tests with AddressSanitizer and UndefinedBehaviorSanitizer on the PC without reporting errors. The initial environment prevented the leak check. A new run of the six tests inside a Bubblewrap with isolated network and read-only sources passed with LeakSanitizer active.

### Traffic in the guest

The 11 rounds delivered 352 of 352 UDP echoes of 1,024 bytes, with 14 DNS queries and eight DHCP leases on VLAN 600. The IPv4 test confirmed an MTU of 1,500 bytes, delivery of 1,472 UDP payload bytes and local rejection of 1,473 with fragmentation prohibited. The sequential TCP test transferred 32,768 bytes per direction in each round. In the simultaneous one, each direction transferred 26,624 UDP bytes and 131,072 TCP bytes.

| Round | Interface | Session / generation | DNS | Echo p50 in ms | Echo p95 in ms | Simultaneous UDP per direction in Mbit/s | Simultaneous TCP per direction in Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0.047 | 0.102 | 15.685 | 99.167 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0.048 | 0.111 | 16.183 | 92.428 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0.050 | 0.128 | 19.364 | 82.936 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0.053 | 0.140 | 67.417 | 99.316 |
| 5 | `pon0` | 2 / 10 | 1 | 0.047 | 0.126 | 88.926 | 141.055 |
| 6 | `pon0.600` | 108 / 11 | 1 | 0.049 | 0.148 | 9.004 | 127.482 |
| 7 | `pon0.600` | 109 / 12 | 1 | 0.049 | 0.120 | 9.369 | 122.850 |
| 8 | `pon0.600` | 109 / 151 | 1 | 0.048 | 0.130 | 16.307 | 91.936 |
| 9 | `pon0.600` | 110 / 152 | 1 | 0.046 | 0.112 | 10.515 | 136.820 |
| 10 | `pon0.600` | 111 / 153 | 1 | 0.049 | 0.095 | 32.522 | 95.752 |
| 11 | `pon0.600` | 112 / 154 | 1 | 0.095 | 0.438 | 14.066 | 75.717 |

These times include the emulated execution and the response of the virtual peer. They do not estimate the latency or the capacity of the fiber.

### Verified resumptions

| Simulated failure | Rounds | Session | Generation | Closing in ms | Resumption in s |
| --- | --- | --- | --- | ---: | ---: |
| Signal | 6 → 7 | 108 → 109 | 11 → 12 | 2.518 | 9.884 |
| Power | 8 → 9 | 109 → 110 | 151 → 152 | 2.605 | 9.872 |
| Isolation | 9 → 10 | 110 → 111 | 152 → 153 | 2.008 | 10.497 |
| Supervision deadline | 10 → 11 | 111 → 112 | 153 → 154 | 1.859 | 10.487 |

Both intervals start at the failure request. The first ends with the interface down and the second with the 1,472-byte UDP exchange after the return. In each failure there was one pending TX descriptor, one frame discarded without service and one IPv4 address still present. The new generation requires removal of the previous address. The four individual reads matched the series. The comparator accepted the original pairs of `bd2e7550` and `e1e151e9` and rejected the two crossings between the versions.

### Virtual bridge resumption

| Interface | Forwarding in ms | DHCP in ms | Simultaneous exchange in ms |
| --- | ---: | ---: | ---: |
| lan1 | 4.894 | 27.471 | 27.567 |
| lan2 | 5.393 | 24.256 | 24.366 |
| lan3 | 5.552 | 27.234 | 27.298 |
| lan4 | 5.801 | 22.260 | 22.378 |
| ap0 | 5.571 | 28.395 | 28.511 |

## Artifacts

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` in this version's kit | 4134375 | `782ec694c18104b319afbc10c5d98ddf653e1c2f3a28ad468bebefafd358a1fa` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-e1e151e9.zip` | 4270860 | `123282b9820818c9fdacd7132602b614ea6228396bad3effb37b913ba64f47ac` |
| `artifacts/QEMU-e1e151e9.zip` | 10966 | `05daf354e8c9b633ca35e30d8798e7af4c029841a8a6a660f9ce3ca1e92bc9c6` |
| [gpon/exemplo-trafego.json](../../../openwrt/gpon/exemplo-trafego.json) | 19605 | `225a4da558ed196d3d09415cdd25cc3e7b755cfdcfaaae511f900151571e26ca` |
| [gpon/exemplo-protecao.json](../../../openwrt/gpon/exemplo-protecao.json) | 3931 | `c5ed7597fc0d8e5fb8fb2dce02bd9bb747d37dfee640a35ee7de2c0207051119` |

The SHA-256 of the kernel notes is `edc373e1c04c89e0546e4a0f4192587eb7c0e20701c0c6dfc6f1048a1a9d3f9d`. The kit contains the traffic record. The recovery ZIP is separate so as to check whether the files belong to the same run.

## Coverage by item

Each line summarizes the available software evidence. The physical criteria remain open in the [backlog](../../planning/BACKLOG.md).

| ID | Result |
| --- | --- |
| [GPON-01](../../planning/BACKLOG.md#gpon-01) | PC · Diagnostic with a simulated adapter distinguished permission denied, port busy and missing tool. No real port was queried. |
| [GPON-02](../../planning/BACKLOG.md#gpon-02) | PC · The reader kept the invalid byte warning and the prompt in test data. |
| [GPON-03](../../planning/BACKLOG.md#gpon-03) | PC · Identical rebuild and CRC of the RAM load checked by simulation. |
| [GPON-04](../../planning/BACKLOG.md#gpon-04) | PC · 23 register regions, GMAC0 route to CPU 9, GPIO, radio and configuration without MTD checked in the image. |
| [GPON-05](../../planning/BACKLOG.md#gpon-05) | PC and emulated MIPS · Three simulated reads, eight selector combinations and LuCI texts checked. Boot change rejected. |
| [GPON-06](../../planning/BACKLOG.md#gpon-06) | Virtual LAN · Four LANs and one Ethernet pair for the AP recovered DHCP and traffic. The bridge delivered 480 sequential frames and 1,920 in the two simultaneous matrices. |
| [GPON-07](../../planning/BACKLOG.md#gpon-07) | PC · Fictitious records before, in RAM and after the return compared. No physical reboot. |
| [GPON-08](../../planning/BACKLOG.md#gpon-08) | Local code · Parameters of the archived script identified in check_init.py. The physical revision remains unknown. |
| [GPON-09](../../planning/BACKLOG.md#gpon-09) | PC and QEMU · The comparator checked 30 fictitious protection events. The virtual controller blocked a new startup after uncertain shutdown. |
| [GPON-10](../../planning/BACKLOG.md#gpon-10) | PC and emulated MIPS · 30 invalid combinations of devices and properties rejected. QEMU · Four invalid I²C bindings, seven contentions for the segment and 24 invalid SMBus completions rejected. |
| [GPON-11](../../planning/BACKLOG.md#gpon-11) | PC and emulated MIPS · 644 invalid application counts rejected on each architecture. QEMU · Four partial applications stopped before the reread. |
| [GPON-12](../../planning/BACKLOG.md#gpon-12) | PC · Fictitious power levels with a maximum error of 0.3 dB in RX and 0.2 dB in TX. Limits and LOS checked. |
| [GPON-13](../../planning/BACKLOG.md#gpon-13) | QEMU · 24 failures after reset rejected before O2. Physical reference pending. |
| [GPON-14](../../planning/BACKLOG.md#gpon-14) | CPU simulation · Clock and reset sequence with artificial controls checked. |
| [GPON-15](../../planning/BACKLOG.md#gpon-15) | QEMU · LOS, LOF and LOM alarms and five interrupt route failures exercised. |
| [GPON-16](../../planning/BACKLOG.md#gpon-16) | PC and emulated MIPS · The 97 bit changes covered by the masks were detected. QEMU exercised mixed traffic, OMCI metadata and 1,980-byte RX. |
| [GPON-17](../../planning/BACKLOG.md#gpon-17) | PC and emulated MIPS · 4,088 late completions, 128 configuration changes and nine retention cases per architecture. QEMU · Simultaneous IRQ, NAPI and simulated stop. |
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
| [GPON-29](../../planning/BACKLOG.md#gpon-29) | PC · Kit of 63 files reproduced and checked. The local check cross-checked six artifacts. The 29 physical criteria remain open. |
