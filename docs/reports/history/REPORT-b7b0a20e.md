# UF-WIFI rev. A · Reset deadlines, controller reads and LAN recovery

**RAM b7b0a20e · 22 December 2026** · [Backlog](../../planning/BACKLOG.md) · [Roadmap](../../planning/ROADMAP.md) · [Readiness matrices](../../bench/PREPARATION.md)

This version stops the simulated initialization when the deadline of one of the five phases expires. The controller reader rejects incomplete responses and preserves the last valid sample. The kit also compares LAN measurements taken before and after each link drop.

**The physical GPON connection remains unproven. Keep the fiber disconnected.** The bench team still needs to identify and measure the transceiver circuit, define the physical limits, integrate control of the lane and the DMA queues and verify the service on an authorized OLT. This round used local tests, emulated MIPS and QEMU without an external interface. There was no access to the board, the physical serial port or the flash. The last documented installed image remains `9c457380`.

## Lane and MAC reset

In [GPON-13](../../planning/BACKLOG.md#gpon-13) and [GPON-14](../../planning/BACKLOG.md#gpon-14), the [reset controller](../../../openwrt/gpon/reset_writer.c) receives five absolute deadlines on the same monotonic time base. Each phase also respects the total deadline. A new query does not restart the count. The tests reject a missing limit or a sequence that goes backwards. The time values used in the tests are artificial.

| Phase | Expiry points in the self-test | Writes performed before expiry in the QEMU scenario |
| --- | ---: | --- |
| Mode selection | 3 | None |
| Sync wait | 6 | None |
| Clock and reset start | 9 | Clock only |
| Reset release | 3 | Clock and reset start. The reset bit remains asserted |
| Completion wait | 4 | Clock, reset start and release |

The [self-test](../../../openwrt/gpon/test_reset.c) checked the 25 points of the five phases and the 28 points of the global deadline, including the checks outside those phases. It also simulated 40 mode changes with the independent sync indication still positive. In each one, the test required the sequence to stop and the result to be retained.

The writer now requires the bus to confirm the change in each of the three commands. In the three tests where the final value looked correct but the operation recorded no change, the attempt ended without a retry. The sequence checks the clock before completing preparation and confirms that reset is asserted in three reads before the release. The six cases of unexpected change in the two bits prevented the release command. A valid completion already on the first read after the release is counted only once.

The [lane model](../../../openwrt/gpon/vm/guest_lane.h) and the [virtual controller](../../../openwrt/gpon/vm/fixture.c) checked the five expiries in the table. None of them opened a new session or attempted a recovery write. The next test was rejected on the same binding. The initial history accumulated 300 induced failures and the last read recorded 414, with a new startup blocked after an unconfirmed shutdown.

The [build](../../../openwrt/build.sh) kept the reset writer out of the board kernel. The `uf-gpon test-reset` command runs the [verified MIPS binary](../../../openwrt/gpon/reset.sha256) on an in-memory copy. The [checker](../../../openwrt/gpon/replay_reset.py) requires the three success messages in order and an exit confirmation. The physical lane and the burst timings require independent validation.

## State reads

The optimized build revealed that a read without a value could leave a field undefined. The fix was applied in [uf_word](../../../openwrt/gpon/rtl9607c_gpon.h), also used by the driver diagnostics. A read starts with the invalid marker of all bits set to one. The destination receives the value only after a zero return and valid filling.

The [shared test](../../../openwrt/gpon/test_core.c) exercised the cases below on each architecture for [GPON-15](../../planning/BACKLOG.md#gpon-15) and [GPON-21](../../planning/BACKLOG.md#gpon-21).

| Sequence | No value | Positive return with a plausible value |
| --- | ---: | ---: |
| GTC state | 9 | 9 |
| Preparation | 31 | 31 |
| Confirmation of the ONU-ID assignment in O5 | 35 | 35 |

The 150 cases per architecture stopped the sequence at the injected read. The startup self-test also stopped the transaction when one of the 353 reads of the reference path failed, returned all bits set to one, omitted the value or indicated a positive return. The intermediate version `a214b9fc` was left out of the final kit. The records below belong to the new run of the fixed image.

## LAN before and after the drop

For [GPON-06](../../planning/BACKLOG.md#gpon-06), the `--matriz-lan` option compares the four connectors, the logical ports and the PHYs with the board's device tree. The [example](../../../openwrt/gpon/exemplo-lan.json) contains 16 fictitious throughput and loss measurements, one per direction before and after each drop. The return time runs from reconnection to confirmation of traffic in both directions.

The [comparator](../../../openwrt/bench_records.py) applies the targets before rounding and flags repeated connectors, errors, discards, frames on the wrong port, load above the negotiated capacity and changes of speed or duplex. The tests cross-checked the measurements against four artificial monitor reports. Without reports, the `portas_conferidas` field remains false. The example values do not define targets for the board. The virtual bridge has its own results below.

## Local validation

| Environment | Result |
| --- | --- |
| RAM image | Identical rebuild with `bash openwrt/build.sh --recheck`. MIPS kernel of 9,277,952 bytes, 459 entries in the initramfs and DTB of 9,511 bytes. The tree's compiler still emits the inherited `unit_address_vs_reg` warning at `/soc`. |
| PC | 254 tests in the full suite and 232 in the fast one, with cases in common. Both check the management DMA history, including counts of missing or improper responses after the withdrawal. |
| Backlog | Eight verifier tests passed. The three tables of traffic, interrupts and OMCI counters were compared with the exported values, including units and round order. The check included the 20 CSV columns, the binding of the 29 items to the seven stages, the dependencies and the local links in the backlog. The kernel identification was also compared with the report and the three simulated readings. |
| Memory | Eight C tests passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer on the PC, with read-only sources and an isolated network. |
| PC and emulated MIPS | The [shared test](../../../openwrt/gpon/test_shared.py) checked the queues and the rings, 30 I²C route failures, 644 invalid profile application counts and the OMCI sequences of 13 and 42 requests. Each architecture tested 12 creation and removal orders and 20 expected rejections. |
| MIPS on isolated network | 38 tests of Wi-Fi, GPON, VLAN and LuCI. The virtual bridge delivered per run 480 sequential frames, 1,920 in the set of per-pair tests and 4,800 with the concurrent senders, without copies to the PON. The AP's Ethernet pair represents the bridge. There was no measurement of the radio. |
| QEMU | The [test](../../../openwrt/gpon/test_vm.py) finished with `UF_ONU_VM_OK`. Reprocessing the record reproduced exactly the traffic JSON and the recovery ZIP. |
| Kit | Two generations produced identical files. After extraction, the 64 files, the manifest, the individual comparisons, the complete series and the kit examples were checked. The comparison with the previous series rejected the ZIP replacement. |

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
| Signal | 6 → 7 | 126 → 127 | 11 → 12 | 2.586 | 8.721 |
| Power | 8 → 9 | 127 → 128 | 151 → 152 | 1.989 | 9.027 |
| Isolation | 9 → 10 | 128 → 129 | 152 → 153 | 1.959 | 8.913 |
| Supervision deadline | 10 → 11 | 129 → 130 | 153 → 154 | 1.796 | 8.598 |

The intervals start at the failure request. Closing ends when the interface becomes inactive and resumption ends after the 1,472-byte UDP exchange. In each failure there was one pending TX data descriptor, one frame dropped without service and one residual IPv4 address. The new generation waited for the address to be removed.

### Traffic in the guest

The 11 rounds delivered 352 of 352 UDP echoes of 1,024 bytes. The test confirmed eight DHCP leases on VLAN 600, 14 DNS queries and IPv4 MTU of 1,500 bytes. In each direction, the guest transferred 32,768 bytes in the sequential TCP test and 26,624 UDP bytes and 131,072 TCP bytes in the simultaneous tests.

| Round | Interface | Session / generation | DNS | Echo p50 in ms | Echo p95 in ms | Simultaneous UDP per direction in Mbit/s | Simultaneous TCP per direction in Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0.040 | 0.179 | 15.240 | 90.857 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0.045 | 0.094 | 20.990 | 155.175 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0.045 | 0.102 | 92.367 | 137.291 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0.052 | 0.101 | 71.039 | 127.378 |
| 5 | `pon0` | 2 / 10 | 1 | 0.041 | 0.103 | 115.024 | 151.652 |
| 6 | `pon0.600` | 126 / 11 | 1 | 0.047 | 0.127 | 97.001 | 142.756 |
| 7 | `pon0.600` | 127 / 12 | 1 | 0.048 | 0.121 | 10.588 | 149.942 |
| 8 | `pon0.600` | 127 / 151 | 1 | 0.046 | 0.126 | 106.638 | 151.269 |
| 9 | `pon0.600` | 128 / 152 | 1 | 0.050 | 0.113 | 18.261 | 102.857 |
| 10 | `pon0.600` | 129 / 153 | 1 | 0.049 | 0.106 | 53.946 | 98.348 |
| 11 | `pon0.600` | 130 / 154 | 1 | 0.044 | 0.108 | 27.585 | 133.808 |

The times include virtual machine scheduling and the peer's response. They do not estimate the latency or capacity of the fiber.

### Virtual bridge resumption

The [isolated test](../../../openwrt/test_bridge.py) passed three times with the same image. The table shows the median of each time from the command to re-enable the interface. The simultaneous exchange ends when the test receives a frame of 1,514 bytes in each direction.

| Interface | Forwarding in ms | DHCP in ms | Simultaneous exchange in ms |
| --- | ---: | ---: | ---: |
| lan1 | 5.183 | 24.661 | 24.777 |
| lan2 | 5.560 | 22.941 | 23.078 |
| lan3 | 7.689 | 29.062 | 29.186 |
| lan4 | 5.856 | 24.863 | 24.984 |
| ap0 | 5.311 | 26.616 | 26.708 |

### Concurrent traffic during the drops

Each active interface sent 48 frames to **each one** of the others. A barrier synchronized the senders in four bursts. The test verified the bytes and the order per path, rejected extra copies and kept listening on `pon0` and on the disabled interface. It also checked the packet, byte, error and drop counters at both ends of each active virtual pair. The counters include other protocols, so they serve as a floor for packets and bytes. The exact count uses the test frames.

| State | Paths | Frames | Bytes per port and direction | 1st test in ms | 2º em ms | 3º em ms | Median in Mbit/s per port and direction |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Before the drops | 20 | 960 | 131,072 | 7.616 | 5.733 | 7.240 | 144.8 |
| lan1 down | 12 | 576 | 98,304 | 7.005 | 9.008 | 3.664 | 112.3 |
| lan2 down | 12 | 576 | 98,304 | 8.338 | 10.580 | 3.113 | 94.3 |
| lan3 down | 12 | 576 | 98,304 | 4.277 | 6.229 | 4.470 | 175.9 |
| lan4 down | 12 | 576 | 98,304 | 9.105 | 8.333 | 6.420 | 94.4 |
| ap0 down | 12 | 576 | 98,304 | 6.026 | 5.548 | 6.824 | 130.5 |
| After the resumptions | 20 | 960 | 131,072 | 11.295 | 8.031 | 9.836 | 106.6 |

Each run delivered 4,800 of 4,800 frames in seven windows of concurrent traffic, with 2,880 during the five drops. No test frame appeared on the wrong interface. The counters of the active ends indicated no new errors or drops. The AP's Ethernet pair took part in 1,920 of those frames. The previous per-pair and sequential tests remain separate from this count.

The rate uses the bytes after the 14-byte Ethernet header and the common interval up to the last reception. It includes PC scheduling, synchronization and processing in Python. It is a reference for repeating this virtual test. LAN negotiation, the board DMA and the radio remain unmeasured in this version.

### How to check without accessing the board

To reproduce the transmission checks with an already built tree, run `python3 -B openwrt/gpon/test_shared.py` with `UF_QEMU_MIPS` pointing to the static emulator. For the bridge and controller tests, see the [execution guide](../../../openwrt/README.md).

At the repository root, with both ZIP files present, run the following commands.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-b7b0a20e.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-b7b0a20e.zip --json
python3 -B openwrt/offline.py --matriz-lan openwrt/gpon/exemplo-lan.json --json
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --artefatos
```

## Artifacts

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` in this version's kit | 4137783 | `bd0e922f35fa0fb6d0a72a8e35d06f22ef8c557214060d2ff79d7957e67a2e0a` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-b7b0a20e.zip` | 4280350 | `9c766e4dd89bebf5b2cf26f29328a9a7025d7c4f755580f77ad1cc475d9b9872` |
| `artifacts/QEMU-b7b0a20e.zip` | 10966 | `3583b2e0586b28719b0fc52987724a5f4b5a8ff5aeefa320a6aac44e80c5f723` |
| [gpon/exemplo-trafego.json](../../../openwrt/gpon/exemplo-trafego.json) | 19605 | `707dacecc104e034e7e94e7aad9f6f8ce1603520874e9198a4138886a29cab39` |
| [gpon/exemplo-protecao.json](../../../openwrt/gpon/exemplo-protecao.json) | 7290 | `feee2f9065a65b594fa19414c8e021c0bedd3f769447c3e2770e00006dddb0a2` |

The kernel notes have SHA-256 `d394fbdc71e669de0b71faa484a0ed9d224d1e79d4b28d87d5fc91519f9c7fa8`. The kit includes the traffic records and the fictitious protection example. The recovery ZIP is separate.

## Coverage by item

The [29 items](../../planning/BACKLOG.md) remain open. Each row identifies the scope of the available evidence.

| ID | Result |
| --- | --- |
| [GPON-01](../../planning/BACKLOG.md#gpon-01) | PC · Diagnostic with a simulated adapter distinguished permission denied, port busy and missing tool. No real port was queried. |
| [GPON-02](../../planning/BACKLOG.md#gpon-02) | PC · The reader kept the invalid byte warning and the prompt in test data. |
| [GPON-03](../../planning/BACKLOG.md#gpon-03) | PC · Identical rebuild and CRC of the RAM load checked by simulation. |
| [GPON-04](../../planning/BACKLOG.md#gpon-04) | PC · 23 register regions, GMAC0 route to CPU 9, GPIO, radio and configuration without MTD checked in the image. |
| [GPON-05](../../planning/BACKLOG.md#gpon-05) | PC and emulated MIPS · Three simulated reads, eight selector combinations and LuCI texts checked. Boot change rejected. |
| [GPON-06](../../planning/BACKLOG.md#gpon-06) | Virtual LAN · Four LANs and the AP pair recovered DHCP and traffic. In each of the three tests, 480 sequential frames arrived, 1,920 in the per-pair tests and 4,800 of 4,800 with concurrent senders. PC · Simulated matrix with 16 throughput and loss measurements, four return times and comparison with four reports. |
| [GPON-07](../../planning/BACKLOG.md#gpon-07) | PC · Fictitious records before, in RAM and after the return compared. No physical reboot. |
| [GPON-08](../../planning/BACKLOG.md#gpon-08) | Local code · Parameters of the archived script identified in check_init.py. The physical revision remains unknown. |
| [GPON-09](../../planning/BACKLOG.md#gpon-09) | PC and QEMU · 59 fictitious protection events. The controller requested the cutoff before NAPI removal in four service losses and blocked a new startup after an uncertain shutdown. |
| [GPON-10](../../planning/BACKLOG.md#gpon-10) | PC and emulated MIPS · 30 invalid combinations of devices and properties rejected. QEMU · Four invalid I²C bindings, seven contentions for the segment and 24 invalid SMBus completions rejected. |
| [GPON-11](../../planning/BACKLOG.md#gpon-11) | PC and emulated MIPS · 644 invalid application counts rejected on each architecture. QEMU · Four partial applications interrupted before readback. Shutdown confirmation preceded the wait for NAPI in the four simulated service interruptions. |
| [GPON-12](../../planning/BACKLOG.md#gpon-12) | PC · Fictitious power levels with a maximum error of 0.3 dB in RX and 0.2 dB in TX. Limits and LOS checked. |
| [GPON-13](../../planning/BACKLOG.md#gpon-13) | PC and emulated MIPS · Independent deadlines checked at 25 points across five phases and 40 mode changes rejected. QEMU · Five expired deadlines, 24 failures after reset and 192 GMAC failures prevented O2. Physical reference pending. |
| [GPON-14](../../planning/BACKLOG.md#gpon-14) | PC and emulated MIPS · Three commands without a confirmed change and six unstable reset readings rejected. The self-test accepted completion on the first reading after release. |
| [GPON-15](../../planning/BACKLOG.md#gpon-15) | QEMU · LOS, LOF and LOM alarms and five interrupt path failures exercised. PC and emulated MIPS · Empty readings or readings with a positive return rejected at the nine GTC positions and the 31 preparation positions. |
| [GPON-16](../../planning/BACKLOG.md#gpon-16) | PC and emulated MIPS · 1,026 TX formats with 128 changes per format. QEMU · 159 altered returns rejected per traffic type, two intact returns accepted and 1,980-byte RX. |
| [GPON-17](../../planning/BACKLOG.md#gpon-17) | PC and emulated MIPS · 36,720 TX queue configurations and 1,893,120 mismatches detected per architecture. RX · 384 state readings, 33 holds and 4,088 late completions. QEMU · Seven conflicts rejected, three DMA checks before O2 and four stops with IRQ masked before the simulated optical cutoff. |
| [GPON-18](../../planning/BACKLOG.md#gpon-18) | QEMU · Four offers outside the profile, 76 queue read failures and three incorrect reservations rejected. PC and emulated MIPS · 19 withdrawal cases per architecture. |
| [GPON-19](../../planning/BACKLOG.md#gpon-19) | PC · The three fictitious routes in the queue file matched the table in the guest's C code. Real OLT profile pending. |
| [GPON-20](../../planning/BACKLOG.md#gpon-20) | PC · Record format tested with attenuation and the ability to measure bursts declared in fictitious data. |
| [GPON-21](../../planning/BACKLOG.md#gpon-21) | QEMU · 67 automatic entries into O5, including 61 management channel failure tests. One of them simulated a pending response with no position in the GMAC ring. PC and emulated MIPS · 70 invalid readings rejected during the check of the simulated assignment. |
| [GPON-22](../../planning/BACKLOG.md#gpon-22) | PC · Simulated request in O5, provider failure and handling without repetition tested. Real method undefined. |
| [GPON-23](../../planning/BACKLOG.md#gpon-23) | PC and emulated MIPS · The 13 and the 42 OMCI requests matched the C code. The 12 creation and withdrawal orders and the 20 expected rejections were checked per architecture. |
| [GPON-24](../../planning/BACKLOG.md#gpon-24) | PC and QEMU · Queue matching by generation, 45 GEM read failures rejected and eight virtual observations in clear mode checked. |
| [GPON-25](../../planning/BACKLOG.md#gpon-25) | QEMU · 352 of 352 UDP echoes and IPv4 MTU of 1,500 bytes. In the 11 rounds, each direction transferred 32,768 TCP bytes in sequence and 131,072 in the simultaneous test. |
| [GPON-26](../../planning/BACKLOG.md#gpon-26) | QEMU and emulated MIPS · Eight leases on VLAN 600 and 14 DNS queries with confirmed source and return interface. Old IPv4 blocked on pon0 and five VLANs. |
| [GPON-27](../../planning/BACKLOG.md#gpon-27) | QEMU · Four timed withdrawals and resumptions. Each resumption confirmed two OMCI requests and two responses. The bindings, the WAN and the counters matched the traffic rounds. |
| [GPON-28](../../planning/BACKLOG.md#gpon-28) | Isolated bridge · Per test, the AP peer took part in 192 frames in sequence, 768 per pair and 1,920 with concurrent senders. It recovered DHCP and traffic. Radio without a physical test. |
| [GPON-29](../../planning/BACKLOG.md#gpon-29) | PC · Kit of 64 files reproduced and checked. The local check cross-checked six artifacts. The 29 physical criteria are still open. |
