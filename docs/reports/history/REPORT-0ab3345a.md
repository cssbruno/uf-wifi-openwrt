# UF-WIFI rev. A · GMAC rings and service recovery

**RAM 0ab3345a · 22 December 2026** · [Backlog](../../planning/BACKLOG.md) · [Roadmap](../../planning/ROADMAP.md) · [Bench guide](../../bench/BENCH-GUIDE.md)

**The physical GPON connection remains unproven.** This round used local files, an isolated virtual network and emulation. There was no access to the board's UART, the flash, the transceiver or a real OLT. The last known installed version is `9c457380`. The image previously tested in RAM on the board was `fc70664e`. Keep the fiber disconnected.

## What changed

The [GMAC driver](../../../openwrt/gpon/gmac.patch) provides an independent read of the shared ring settings. The [DMA control](../../../openwrt/gpon/rtl9607c_dma.h) checks the alignment and the 32-bit address ranges. It rejects overlap between the RX and TX descriptors or with the descriptor and data area of the management channel. Under the RTNL lock, it twice compares the stable fields of eight registers with the driver configuration. The check covers format, engine enablement, tag preservation, DMA bases and the two representations of the RX capacity.

The [controller](../../../openwrt/gpon/rtl9607c_controller.c) requires the check when associating the queues, before and after queuing the ACK of the management GEM assignment, when configuring data and during supervision. A failure before the send prevents the ACK. A failure after the send prevents opening the channel and avoids a second acknowledgment. Loss of RX in the active session stops the simulated service.

The `uf-gpon gmac` diagnostic only reads the necessary fields and returns a status without addresses. The local port comparison requires two GMAC confirmations, one before and another after the three pings. The test with registers in memory does not prove that the physical bus accepts the same read, that the OMCI queue is independent or that the engine has stopped.

The kit includes [three fictitious samples](../../../openwrt/gpon/exemplo-amostras.json) and a [fictitious return](../../../openwrt/gpon/exemplo-retorno.json). The [checker](../../../openwrt/bench_records.py) compares the LuCI transcription with the lane fields, the reset and the three selectors. The optional collector checks the continuity of the boot and omits the session identifier. The return comparison uses versions, profile, mode, VLANs, port, local responses and access to LuCI. The program does not observe the origin of the files and does not reboot the board.

## Local validation

| Environment | Observed result |
| --- | --- |
| MIPS build | Identical image and DTB on rebuild. Kernel of 9,265,664 bytes and 459 entries in the initramfs. The inherited `unit_address_vs_reg` warning in `/soc` persists. |
| PC | 223 tests in the full suite and 201 in the quick one. The suites have cases in common. |
| Emulated MIPS on a private network | 38 tests of Wi-Fi, GPON, VLAN and LuCI. |
| Isolated bridge | 480 frames on 20 paths after the link returned. No copy on the PON or the other ports. The AP interface is virtual. |
| [Register comparison](../../../openwrt/gpon/test_shared.py) | PC and emulated MIPS, with 1,024 RX and 2,048 TX descriptors. On each architecture, 97 one-bit changes rejected and 159 outside the masks accepted. The ring crossing the 32-bit limit was rejected. |
| [QEMU without an external network card](../../../openwrt/gpon/test_vm.py) | 64 read failures, a missing reader and seven invalid DMA layouts rejected. Six failures of the interrupt path on the GTC counter and nine TO1 expiries. |
| Management channel | 51 automatic entries into O5. They include 21 failures at two moments each, one expiry during the message and two failures with the channel open. There are 45 failure tests included in the total. |
| Guest network | 352 UDP responses for 352 sends. In the 11 rounds, each TCP direction carried 32,768 bytes. Round-trip medians of 0.054 to 1.252 ms and 95th percentiles of 0.179 to 4.898 ms. Aggregate TCP of 11.76 Mbit/s upstream and 22.56 downstream. These numbers depend on the emulator. |
| DHCP and sessions | Eight leases on VLAN 600. The renewal test verified a DNS change, loss of the lease, cleanup and return. The guest discarded 60 old RX frames, four probes during inactivity and 18 frames rejected at admission. |
| Extracted kit | Two identical generations with 57 files. Manifest, image, examples, four individual records and the QEMU sequence checked with no mismatch. |

### Four recoveries in the same execution

| Virtual failure | Session before → after | Generation before → after | TX pending at failure | RX discarded without service |
| --- | --- | --- | --- | --- |
| Loss of signal | 108 → 109 | 11 → 12 | 1 | 1 |
| Loss of power confirmation | 109 → 110 | 72 → 73 | 1 | 1 |
| Loss of isolation | 110 → 111 | 73 → 74 | 1 | 1 |
| Supervision deadline expired | 111 → 112 | 74 → 75 | 1 | 1 |

The eight virtual GEM observations agreed with the simulated service in clear mode. Each failure left an old IPv4 on the interface, with the service blocked. The power reading was altered in the model. The test did not cut the power to the board. Between the first and the second failure there were other service changes in the same session. The checker admits generation advances and rejects regressions.

## Artifacts

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` in this version's kit | 4133751 | `edb557d45768fe1e0179c504d38d780c3e2fd53c7ea37310fe308c2d052236b7` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-0ab3345a.zip` | 4251841 | `809cc94371434795dfd3df1659abe75a2e57c8d65e7b4303a787c6566c271a96` |
| `artifacts/QEMU-0ab3345a.zip` | 10915 | `270d876d1ba08b073b0e8d5a766368c1cc79094a7f04819100991a04e3605d4f` |

The SHA-256 of the kernel notes of this image is `00c6320ea6c0b4a7e0619ed301daaf24c1bf09698ccb77672740c40c383836d9`. The comparison of notes identifies the kernel. To detect a reboot of the same kernel, the optional collection also compares the boot identifier in memory.

## Coverage by item

Each row describes a partial software check or the analysis of the local implementation. **The 29 bench criteria remain open.** See the [preparation matrices](../../bench/PREPARATION.md) for the integration hypotheses and the fields still without measurement.

| Item | Evidence from this round |
| --- | --- |
| [GPON-01](../../planning/BACKLOG.md#gpon-01) | PC · Diagnostic with a simulated adapter distinguished permission denied, port busy and missing tool. No real port was queried. |
| [GPON-02](../../planning/BACKLOG.md#gpon-02) | PC · The reader kept the invalid byte warning and the prompt in test data. |
| [GPON-03](../../planning/BACKLOG.md#gpon-03) | PC · Identical rebuild and CRC of the RAM load checked by simulation. |
| [GPON-04](../../planning/BACKLOG.md#gpon-04) | PC · 23 register regions, GMAC0 route to CPU 9, GPIO, radio and configuration without MTD checked in the image. |
| [GPON-05](../../planning/BACKLOG.md#gpon-05) | PC and emulated MIPS · Three simulated reads, eight selector combinations and LuCI texts checked. Boot change rejected. |
| [GPON-06](../../planning/BACKLOG.md#gpon-06) | Virtual LAN · 20 paths and 480 frames after return. The comparison requires two GMAC confirmations per port in four artificial reports. |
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
| [GPON-18](../../planning/BACKLOG.md#gpon-18) | QEMU · 4,096 VLAN entries, five port checks and 20 bus failures exercised. |
| [GPON-19](../../planning/BACKLOG.md#gpon-19) | PC · Fictitious test profile checked. The real OLT has not yet been identified. |
| [GPON-20](../../planning/BACKLOG.md#gpon-20) | PC · Record format tested with attenuation and the ability to measure bursts declared in fictitious data. |
| [GPON-21](../../planning/BACKLOG.md#gpon-21) | QEMU · 51 entries into O5, including 45 management channel failure tests. |
| [GPON-22](../../planning/BACKLOG.md#gpon-22) | PC · Simulated request in O5, provider failure and handling without repetition tested. Real method undefined. |
| [GPON-23](../../planning/BACKLOG.md#gpon-23) | PC and QEMU · 13 OMCI requests in ten classes and basic and extended formats exercised. |
| [GPON-24](../../planning/BACKLOG.md#gpon-24) | QEMU · 45 GEM read failures rejected and eight virtual reads in clear mode checked. |
| [GPON-25](../../planning/BACKLOG.md#gpon-25) | QEMU · 352 of 352 UDP responses and 32,768 TCP bytes per direction in the 11 rounds. |
| [GPON-26](../../planning/BACKLOG.md#gpon-26) | QEMU and emulated MIPS · Eight DHCP leases on VLAN 600 and blocking of the old IPv4 on pon0 and five VLANs. |
| [GPON-27](../../planning/BACKLOG.md#gpon-27) | QEMU · Four failures and recoveries checked individually and in sequence with no mismatches. |
| [GPON-28](../../planning/BACKLOG.md#gpon-28) | Isolated bridge · The interface that stands in for the AP exchanged 192 frames on eight paths. Radio without a physical test. |
| [GPON-29](../../planning/BACKLOG.md#gpon-29) | PC · Kit of 57 files reproduced and checked. Each of the 29 items distinguishes the local evidence from the physical acceptance. |
