# UF-WIFI rev. A · DMA startup and optical shutdown

**RAM 3b14c203 · 22 December 2026** · [Backlog](../../planning/BACKLOG.md) · [Roadmap](../../planning/ROADMAP.md) · [Readiness matrices](../../bench/PREPARATION.md)

Startup now checks whether the LAN DMA rings remain configured during reset. On a full stop, the controller requests the inhibit and the power cutoff before waiting for receive processing to finish. The changes cover part of [GPON-09](../../planning/BACKLOG.md#gpon-09), [GPON-11](../../planning/BACKLOG.md#gpon-11), [GPON-13](../../planning/BACKLOG.md#gpon-13), [GPON-14](../../planning/BACKLOG.md#gpon-14) and [GPON-17](../../planning/BACKLOG.md#gpon-17).

**The physical GPON connection is still unavailable. Keep the fiber disconnected.** Validation used local files, the PC, emulated MIPS and a QEMU guest without an external interface. There was no access to the board, the physical UART or the flash. The last documented installed image remains `9c457380`. Still missing are the electrical identification of the transceiver, control of the signals on the board, integration of the queues and the scheduler, as well as proven registration and traffic with an authorized OLT.

## Before starting a session

The [controller](../../../openwrt/gpon/rtl9607c_rxtx.c) checks the Ethernet device, the management ring and the party responsible for reception. It also verifies whether there are pending PON and OMCI data reservations or transfers. The [shared GMAC read](../../../openwrt/gpon/rtl9607c_dma.h) goes through eight registers twice. Startup aborts the attempt on error, without releasing a previous transfer to make room.

| Check | Injected errors | Result in the guest |
| --- | ---: | --- |
| Profile checked, before preparing the optical path | 64 | No preparation or reset write |
| Right after reset and profile readback | 64 | The attempt ended without a new session |
| After checking isolation, VLANs and interrupt | 64 | No interrupt was requested for the new session |
| Different ring, busy ring or NAPI, pending data or management reservation or transfer | 7 | The previous state remained intact and the reset did not start |

The [startup test](../../../openwrt/gpon/vm/fixture.c) injects an altered value, a read error, an unexpected positive return and success without filling in the result. In each of the 192 read cases, it checks that the attempt ends at the first mismatch, with no change to the switch tables, with the output blocked and the simulated power off. The seven resource conflicts are independent of this matrix. The previous 24 cases of failure after reset remain in the test.

The first QEMU run stopped because the verifier still expected an IRQ failure as the last event. The [updated test](../../../openwrt/gpon/vm/verify.sh) requires `last=dma phase=0 trips=295` after 96 previous failures and the 199 new cases. The full run finished with 409 induced failures recorded and a new startup blocked after an unconfirmed shutdown.

## Stop order

1. The controller stops frame admission and prevents rearming of the management interrupt. The LAN keeps its interrupt.
2. Outside the queue lock, it calls `halt`, verifies the inhibit, tries to cut the power and reads the independent confirmations. Even a failure to read the mask does not eliminate the cutoff request.
3. Only then does it wait for NAPI completion and remove receive processing. Returning the memory still depends on confirmation that the DMA has stopped. The mere withdrawal of an OMCI grant keeps the power on.

In the four simulated losses in O5, the [virtual power supply](../../../openwrt/gpon/vm/guest_lane.h) observed the queue closed, interrupt dispatch blocked and NAPI still installed with the ring under the session's control. Inspection of the compiled MIPS kernel confirmed the sequence `uf_omcc_mask_irq`, `uf_optics_shutdown`, `uf_omcc_drain_irq`. The call to `napi_disable` is in the last function. The [build](../../../openwrt/build.sh) verifies the presence of these functions and still refuses to include the physical reset writer.

This order does not determine the circuit's reaction time. The independent physical block, clock stability, deadlines and continuity of the copper links require measurement.

## Protection records

The [comparator](../../../openwrt/measurements.py) accepts the four tests of the `v1` format and the seven of `v2`. The [example](../../../openwrt/gpon/exemplo-protecao.json) contains 59 events with fictitious times. The three new records distinguish the stage of the DMA failure by the preceding milestones. All require the first DMA error in phase 0, a single additional occurrence, continuous inhibit and independent power feedback.

The duration of the shutdown on failure starts when the error is observed. The wait for the command is part of this interval. The tests cover the swapping of stages, a fast final confirmation after excessive delay and counter saturation at the last reading. The limits in the file serve only to test the comparison.

## Local validation

| Environment | Result |
| --- | --- |
| RAM image | Identical rebuild with `bash openwrt/build.sh --recheck`. 9,273,856-byte MIPS kernel, 459 entries in the initramfs and 9,511-byte DTB. The tree compiler still emits the inherited `unit_address_vs_reg` warning on `/soc`. |
| PC | 249 tests in the full suite and 227 in the quick one, with cases in common. Both check the management DMA history, including counts of missing or improper responses after withdrawal. |
| Backlog | Eight verifier tests passed. The three tables of traffic, interrupts and OMCI counters were compared with the exported values, including units and round order. The check included the 20 CSV columns, the binding of the 29 items to the seven stages, the dependencies and the local links in the backlog. The kernel identification was also compared with the report and the three simulated readings. |
| Memory | Seven C tests passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer on the PC, with read-only sources and an isolated network. |
| PC and emulated MIPS | The [shared test](../../../openwrt/gpon/test_shared.py) checked the queues and the rings, 30 I²C route failures, 644 invalid profile application counts and the OMCI sequences of 13 and 42 requests. Each architecture tested 12 creation and removal orders and 20 expected rejections. |
| MIPS on isolated network | 38 tests of Wi-Fi, GPON, VLAN and LuCI. The virtual bridge delivered per run 480 sequential frames, 1,920 in the set of per-pair tests and 4,800 with the concurrent senders, without copies to the PON. The AP's Ethernet pair represents the bridge. There was no measurement of the radio. |
| QEMU | The [test](../../../openwrt/gpon/test_vm.py) finished with `UF_ONU_VM_OK`. Reprocessing the record reproduced exactly the traffic JSON and the recovery ZIP. |
| Kit | Two generations produced identical files. After extraction, the 63 files, the manifest, the individual comparisons, the complete series and the kit examples were checked. The comparison with the previous series rejected the ZIP replacement. |

### Recovery and management counters

The [comparator](../../../openwrt/offline.py) reports the change in accepted requests and completed responses up to the failure and during the resumption. The accumulated difference between these counters does not measure how many descriptors are pending. An individual record may have a different load. The test of two requests and two responses per resumption applies to the programmed QEMU sequence.

| Failure | Requests up to the failure | Responses completed up to the failure | Requests in the resumption | Responses in the resumption |
| --- | ---: | ---: | ---: | ---: |
| Signal | 1 | 0 | 2 | 2 |
| Power | 1 | 0 | 2 | 2 |
| Isolation | 0 | 0 | 2 | 2 |
| Supervision deadline | 1 | 0 | 2 | 2 |

The guest delays one response in three of the four tests and invalidates the previous completion after the withdrawal. In each resumption, it programs the T-CONT and creates the GEM. The series confirms that no new full-queue blocks, old management drops, interrupt recoveries, expirations, TO1 timeouts or IRQ failures appeared during those windows. The test also verifies that completed responses never exceed accepted requests in the guest records.

| Simulated failure | Rounds | Session | Generation | Closing in ms | Resumption in s |
| --- | --- | --- | --- | ---: | ---: |
| Signal | 6 → 7 | 126 → 127 | 11 → 12 | 2.156 | 8.859 |
| Power | 8 → 9 | 127 → 128 | 151 → 152 | 1.722 | 9.303 |
| Isolation | 9 → 10 | 128 → 129 | 152 → 153 | 1.804 | 9.147 |
| Supervision deadline | 10 → 11 | 129 → 130 | 153 → 154 | 1.762 | 9.038 |

The intervals start at the failure request. Closing ends when the interface becomes inactive and resumption ends after the 1,472-byte UDP exchange. In each failure there was one pending TX data descriptor, one frame dropped without service and one residual IPv4 address. The new generation waited for the address to be removed.

### Traffic in the guest

The 11 rounds delivered 352 of 352 UDP echoes of 1,024 bytes. The test confirmed eight DHCP leases on VLAN 600, 14 DNS queries and IPv4 MTU of 1,500 bytes. In each direction, the guest transferred 32,768 bytes in the sequential TCP test and 26,624 UDP bytes and 131,072 TCP bytes in the simultaneous tests.

| Round | Interface | Session / generation | DNS | Echo p50 in ms | Echo p95 in ms | Simultaneous UDP per direction in Mbit/s | Simultaneous TCP per direction in Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0.043 | 0.105 | 64.630 | 117.901 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0.047 | 0.126 | 45.068 | 117.786 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0.050 | 0.122 | 92.497 | 134.048 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0.060 | 0.151 | 64.299 | 84.952 |
| 5 | `pon0` | 2 / 10 | 1 | 0.064 | 0.218 | 106.972 | 116.114 |
| 6 | `pon0.600` | 126 / 11 | 1 | 0.048 | 0.109 | 20.896 | 147.495 |
| 7 | `pon0.600` | 127 / 12 | 1 | 0.051 | 0.115 | 27.686 | 106.425 |
| 8 | `pon0.600` | 127 / 151 | 1 | 0.046 | 0.116 | 33.016 | 144.685 |
| 9 | `pon0.600` | 128 / 152 | 1 | 0.046 | 0.087 | 33.121 | 133.093 |
| 10 | `pon0.600` | 129 / 153 | 1 | 0.046 | 0.100 | 17.881 | 97.034 |
| 11 | `pon0.600` | 130 / 154 | 1 | 0.045 | 0.098 | 20.769 | 128.595 |

The times include virtual machine scheduling and the peer's response. They do not estimate the latency or capacity of the fiber.

### Virtual bridge resumption

The [isolated test](../../../openwrt/test_bridge.py) passed three times with the same image. The table shows the median of each time from the command to re-enable the interface. The simultaneous exchange ends when the test receives a frame of 1,514 bytes in each direction.

| Interface | Forwarding in ms | DHCP in ms | Simultaneous exchange in ms |
| --- | ---: | ---: | ---: |
| lan1 | 4.846 | 24.388 | 24.443 |
| lan2 | 4.807 | 28.324 | 28.412 |
| lan3 | 4.930 | 24.642 | 24.801 |
| lan4 | 2.597 | 24.856 | 24.932 |
| ap0 | 2.802 | 19.576 | 19.644 |

### Concurrent traffic during the drops

Each active interface sent 48 frames to **each one** of the others. A barrier synchronized the senders in four bursts. The test verified the bytes and the order per path, rejected extra copies and kept listening on `pon0` and on the disabled interface. It also checked the packet, byte, error and drop counters at both ends of each active virtual pair. The counters include other protocols, so they serve as a floor for packets and bytes. The exact count uses the test frames.

| State | Paths | Frames | Bytes per port and direction | 1st test in ms | 2º em ms | 3º em ms | Median in Mbit/s per port and direction |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Before the drops | 20 | 960 | 131,072 | 5.038 | 5.866 | 8.263 | 178.8 |
| lan1 down | 12 | 576 | 98,304 | 5.093 | 3.034 | 3.751 | 209.6 |
| lan2 down | 12 | 576 | 98,304 | 4.951 | 4.931 | 5.236 | 158.9 |
| lan3 down | 12 | 576 | 98,304 | 4.854 | 5.083 | 4.662 | 162.0 |
| lan4 down | 12 | 576 | 98,304 | 3.192 | 3.902 | 3.834 | 205.1 |
| ap0 down | 12 | 576 | 98,304 | 4.005 | 3.306 | 3.457 | 227.5 |
| After the resumptions | 20 | 960 | 131,072 | 6.610 | 5.289 | 6.317 | 166.0 |

Each run delivered 4,800 of 4,800 frames in seven windows of concurrent traffic, with 2,880 during the five drops. No test frame appeared on the wrong interface. The counters of the active ends indicated no new errors or drops. The AP's Ethernet pair took part in 1,920 of those frames. The previous per-pair and sequential tests remain separate from this count.

The rate uses the bytes after the 14-byte Ethernet header and the common interval up to the last reception. It includes PC scheduling, synchronization and processing in Python. It is a reference for repeating this virtual test. LAN negotiation, the board DMA and the radio remain unmeasured in this version.

### How to check without accessing the board

To reproduce the transmission checks with an already built tree, run `python3 -B openwrt/gpon/test_shared.py` with `UF_QEMU_MIPS` pointing to the static emulator. For the bridge and controller tests, see the [execution guide](../../../openwrt/README.md).

At the repository root, with both ZIP files present, run the following commands.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-3b14c203.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-3b14c203.zip --json
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --artefatos
```

## Artifacts

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` in this version's kit | 4135543 | `ea2dfb6b108f4da81476050f514a2a0cf8e6962b148445e066ed3cb3de78a77e` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-3b14c203.zip` | 4274437 | `e3107546432f784a688401b5f015f2a7c3307f52563be5ad76d566ec14ea6918` |
| `artifacts/QEMU-3b14c203.zip` | 10966 | `b9805b159a217a0253f20630d0d208991102fefdbe2c05259275172b641b0883` |
| [gpon/exemplo-trafego.json](../../../openwrt/gpon/exemplo-trafego.json) | 19593 | `165f3ebe7a1be73d9fcdebac3faca6478f8ba6bff2f3d1e2cc218fe431a3eca6` |
| [gpon/exemplo-protecao.json](../../../openwrt/gpon/exemplo-protecao.json) | 7290 | `e5926c734b090c92efb217e30c44ea25e7530f2f221208db72fa763958d0a3fb` |

The kernel notes have SHA-256 `a83d6fdcc8b231297b02023d1893182a38fb32e10088aebb46bb62d694c73704`. The kit includes the traffic records and the fictitious protection example. The recoveries ZIP is separate.

## Coverage by item

The [29 items](../../planning/BACKLOG.md) remain open. Each row identifies the scope of the available evidence.

| ID | Result |
| --- | --- |
| [GPON-01](../../planning/BACKLOG.md#gpon-01) | PC · Diagnostic with a simulated adapter distinguished permission denied, port busy and missing tool. No real port was queried. |
| [GPON-02](../../planning/BACKLOG.md#gpon-02) | PC · The reader kept the invalid byte warning and the prompt in test data. |
| [GPON-03](../../planning/BACKLOG.md#gpon-03) | PC · Identical rebuild and CRC of the RAM load checked by simulation. |
| [GPON-04](../../planning/BACKLOG.md#gpon-04) | PC · 23 register regions, GMAC0 route to CPU 9, GPIO, radio and configuration without MTD checked in the image. |
| [GPON-05](../../planning/BACKLOG.md#gpon-05) | PC and emulated MIPS · Three simulated reads, eight selector combinations and LuCI texts checked. Boot change rejected. |
| [GPON-06](../../planning/BACKLOG.md#gpon-06) | Virtual LAN · Four LANs and the AP peer recovered DHCP and traffic. In each of the three tests, 480 sequential frames arrived, 1,920 in the per-pair tests and 4,800 of 4,800 with concurrent senders. |
| [GPON-07](../../planning/BACKLOG.md#gpon-07) | PC · Fictitious records before, in RAM and after the return compared. No physical reboot. |
| [GPON-08](../../planning/BACKLOG.md#gpon-08) | Local code · Parameters of the archived script identified in check_init.py. The physical revision remains unknown. |
| [GPON-09](../../planning/BACKLOG.md#gpon-09) | PC and QEMU · 59 fictitious protection events. The controller requested the cutoff before NAPI removal in four service losses and blocked a new startup after an uncertain shutdown. |
| [GPON-10](../../planning/BACKLOG.md#gpon-10) | PC and emulated MIPS · 30 invalid combinations of devices and properties rejected. QEMU · Four invalid I²C bindings, seven contentions for the segment and 24 invalid SMBus completions rejected. |
| [GPON-11](../../planning/BACKLOG.md#gpon-11) | PC and emulated MIPS · 644 invalid application counts rejected on each architecture. QEMU · Four partial applications interrupted before readback. Shutdown confirmation preceded the wait for NAPI in the four simulated service interruptions. |
| [GPON-12](../../planning/BACKLOG.md#gpon-12) | PC · Fictitious power levels with a maximum error of 0.3 dB in RX and 0.2 dB in TX. Limits and LOS checked. |
| [GPON-13](../../planning/BACKLOG.md#gpon-13) | QEMU · 24 failures after reset and 192 GMAC read failures rejected before O2. Physical reference pending. |
| [GPON-14](../../planning/BACKLOG.md#gpon-14) | CPU simulation · Clock and reset order checked. QEMU · GMAC failures before and after reset and after VLAN inspection prevented the new session. |
| [GPON-15](../../planning/BACKLOG.md#gpon-15) | QEMU · LOS, LOF and LOM alarms and five interrupt route failures exercised. |
| [GPON-16](../../planning/BACKLOG.md#gpon-16) | PC and emulated MIPS · 1,026 TX formats with 128 changes per format. QEMU · 159 altered returns rejected per traffic type, two intact returns accepted and 1,980-byte RX. |
| [GPON-17](../../planning/BACKLOG.md#gpon-17) | PC and emulated MIPS · 36,720 TX queue configurations and 1,893,120 mismatches detected per architecture. RX · 384 state readings, 33 holds and 4,088 late completions. QEMU · Seven conflicts rejected, three DMA checks before O2 and four stops with IRQ masked before the simulated optical cutoff. |
| [GPON-18](../../planning/BACKLOG.md#gpon-18) | QEMU · Four offers outside the profile, 76 queue read failures and three incorrect reservations rejected. PC and emulated MIPS · 19 withdrawal cases per architecture. |
| [GPON-19](../../planning/BACKLOG.md#gpon-19) | PC · The three fictitious routes in the queue file matched the table in the guest's C code. Real OLT profile pending. |
| [GPON-20](../../planning/BACKLOG.md#gpon-20) | PC · Record format tested with attenuation and the ability to measure bursts declared in fictitious data. |
| [GPON-21](../../planning/BACKLOG.md#gpon-21) | QEMU · 67 automatic entries into O5, including 61 management channel failure tests. One of them simulated a pending response with no position in the GMAC ring. |
| [GPON-22](../../planning/BACKLOG.md#gpon-22) | PC · Simulated request in O5, provider failure and handling without repetition tested. Real method undefined. |
| [GPON-23](../../planning/BACKLOG.md#gpon-23) | PC and emulated MIPS · The 13 and the 42 OMCI requests matched the C code. The 12 creation and withdrawal orders and the 20 expected rejections were checked per architecture. |
| [GPON-24](../../planning/BACKLOG.md#gpon-24) | PC and QEMU · Queue matching by generation, 45 GEM read failures rejected and eight virtual observations in clear mode checked. |
| [GPON-25](../../planning/BACKLOG.md#gpon-25) | QEMU · 352 of 352 UDP echoes and IPv4 MTU of 1,500 bytes. In the 11 rounds, each direction transferred 32,768 TCP bytes in sequence and 131,072 in the simultaneous test. |
| [GPON-26](../../planning/BACKLOG.md#gpon-26) | QEMU and emulated MIPS · Eight leases on VLAN 600 and 14 DNS queries with confirmed source and return interface. Old IPv4 blocked on pon0 and five VLANs. |
| [GPON-27](../../planning/BACKLOG.md#gpon-27) | QEMU · Four timed withdrawals and resumptions. Each resumption confirmed two OMCI requests and two responses. The bindings, the WAN and the counters matched the traffic rounds. |
| [GPON-28](../../planning/BACKLOG.md#gpon-28) | Isolated bridge · Per test, the AP peer took part in 192 frames in sequence, 768 per pair and 1,920 with concurrent senders. It recovered DHCP and traffic. Radio without a physical test. |
| [GPON-29](../../planning/BACKLOG.md#gpon-29) | PC · Kit of 63 files reproduced and checked. The local check cross-checked six artifacts. The 29 physical criteria remain open. |
