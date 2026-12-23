# UF-WIFI rev. A · Return of TX descriptors and OMCI responses

**RAM 24b6e91e · 22 December 2026** · [Backlog](../../planning/BACKLOG.md) · [Roadmap](../../planning/ROADMAP.md) · [Preparation matrices](../../bench/PREPARATION.md)

The new image checks the descriptors that the GMAC returns for PON data and management. It also cross-checks the pending OMCI responses against the shared transmit queue. These are advances on items [16](../../planning/BACKLOG.md#gpon-16), [17](../../planning/BACKLOG.md#gpon-17) and [21](../../planning/BACKLOG.md#gpon-21).

**The physical GPON connection remains unavailable.** Keep the fiber disconnected. The board still needs electrical control of the transceiver, mapping of the queues and interrupts, a scheduler and validation with the test OLT. This round used the PC, emulated MIPS and a virtual machine without an external network interface. There was no access to the board, the physical UART or the flash. The most recent installed version with evidence is still `9c457380`.

## Transmission validation

### When the GMAC returns ownership

The [DMA driver](../../../openwrt/gpon/rtl9607c_dma.h) waits for OWN to be returned. After the read barrier, it checks the address against the original mapping and the other fields against the send configuration. The [function that builds the command](../../../openwrt/gpon/rtl9607c_data.h) uses the length saved in the CPU, the traffic type and the position in the ring. The release always uses the address and the length kept by the driver.

| Field | PON data | OMCI response |
| --- | --- | --- |
| Control without OWN | Base `0x30800000`, size and end-of-ring indicator | Base `0x38800000`, size and end-of-ring indicator |
| Destination in the descriptor | Zero, with tag inside the frame | Port 5 in `0x80200000` |
| Route in the descriptor | Zero | `0x00b00000` combined with the seven-bit SID |
| Reserved word | Zero | Zero |
| Altered return during service | Records failure and discard, blocks new sends for that association | The completion reports failure to the controller. The response does not advance the success counter |

**Physical hypothesis pending** — the transmit mode must preserve these fields when returning ownership. Before enabling the PON, the bench must identify which bits the GMAC modifies on the board revision and confirm the handling of CRC, FCS and bit 27. An intact return indicates that the driver recovered the buffer. Reception on the OLT requires its own evidence. The copper descriptors keep the previous check.

### Before processing a request or sending a response

The [controller](../../../openwrt/gpon/rtl9607c_controller.c) cross-checks the CPU records before changing the MIB, when preparing the response and in the supervision checks. It takes the GMAC lock first and then the management queue lock, in the same order as completion. An index by response identifier limits the work to eight positions, even when the ring has 2,048 entries. The check does not access the payload in transit.

- The pending total must match that of the OMCI queue and fit in the space occupied together with the data frames.
- Each position must be within the occupied stretch and respect the transmission order, including when wrapping past the end of the ring. Frames from other queues may appear between two responses.
- The identifier, session, flow, GEM and length must match. A data position cannot confirm an OMCI response.
- A queue mismatch ends the session through the DMA protection mechanism. The withdrawal keeps the RX retention rules of the [previous version](REPORT-6a1be235.md).

### Specific tests

| Environment | Exercise | Result |
| --- | --- | --- |
| PC and emulated MIPS | [Response ordering](../../../openwrt/gpon/test_omcc_tx.c) in eight ring sizes from 16 to 2,048 positions | Per architecture, 36,720 configurations accepted and 1,893,120 changes rejected. The test covered every queue start, from zero to eight responses, including the last 64-bit identifier. |
| PC and emulated MIPS | Return with 128 SIDs, four OMCI lengths, PON data and final or intermediate positions | 1,026 valid combinations per architecture. Each one rejected the 128 individual inversions in the four control and route fields. |
| QEMU | [Private test ring](../../../openwrt/gpon/vm/guest_dma.h) using the kernel DMA API | 159 individual changes in data and 159 in management, including the 32 address bits. Two intact controls passed. The return before the release of OWN was rejected in all 320 cases. |
| QEMU | [Active channel](../../../openwrt/gpon/vm/guest_activation.h) with one response in the controller queue and none in the ring | Session stopped by the DMA protection with the response deadline still valid. |

The [activation test](../../../openwrt/gpon/vm/fixture.c) recorded 67 automatic entries into O5. Among them, 61 management failure scenarios covered 25 failures at two moments of the `Configure_Port-ID` acknowledgment, one deadline expired on the third word, four failures at opening and six with the channel active. The history recorded nine TO1 expiries and six interrupt failures. At the end, the block on a new startup after uncertain shutdown remained at `guard=blocked last=shutdown phase=0 trips=210`.

## Local validation

| Environment | Result |
| --- | --- |
| RAM image | Identical rebuild with `bash openwrt/build.sh --recheck`. MIPS kernel of 9,265,664 bytes, 459 entries in the initramfs and DTB of 9,511 bytes. The tree's compiler still emits the inherited `unit_address_vs_reg` warning in `/soc`. |
| PC | 247 tests in the full suite and 225 in the quick one, with cases in common. Both check the management DMA history, including counts of missing or improper responses after the withdrawal. |
| Backlog | Seven checker tests passed. The check included the 20 CSV columns, the linking of the 29 items to the seven stages, the dependencies and the local links of the backlog. The kernel identification was also compared with the report and with the three simulated reads. |
| Memory | Seven C tests passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer on the PC, with read-only sources and an isolated network. |
| PC and emulated MIPS | The [shared test](../../../openwrt/gpon/test_shared.py) checked the queues and the rings, 30 I²C route failures, 644 invalid profile application counts and the OMCI sequences of 13 and 42 requests. Each architecture tested 12 creation and removal orders and 20 expected rejections. |
| MIPS on isolated network | 38 tests of Wi-Fi, GPON, VLAN and LuCI. The virtual bridge delivered per run 480 sequential frames, 1,920 in the set of per-pair tests and 4,800 with the concurrent senders, without copies to the PON. The AP's Ethernet pair represents the bridge. There was no measurement of the radio. |
| QEMU | The [test](../../../openwrt/gpon/test_vm.py) finished with `UF_ONU_VM_OK`. Reprocessing the record reproduced exactly the traffic JSON and the recovery ZIP. |
| Kit | The first assembly rejected the three-sample example with the previous kernel identifier. After updating the two identifiers of that simulated record, two generations produced identical files. After extraction, the 63 files, the manifest, the individual comparisons, the full series and the kit examples were checked. The comparison with the previous series rejected the ZIP replacement. |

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
| Signal | 6 → 7 | 126 → 127 | 11 → 12 | 4.011 | 14.169 |
| Power | 8 → 9 | 127 → 128 | 151 → 152 | 16.298 | 61.719 |
| Isolation | 9 → 10 | 128 → 129 | 152 → 153 | 88.330 | 38.649 |
| Supervision deadline | 10 → 11 | 129 → 130 | 153 → 154 | 4.314 | 23.976 |

The intervals start at the failure request. Closing ends when the interface becomes inactive and resumption ends after the 1,472-byte UDP exchange. In each failure there was one pending TX data descriptor, one frame dropped without service and one residual IPv4 address. The new generation waited for the address to be removed.

### Traffic in the guest

The 11 rounds delivered 352 of 352 UDP echoes of 1,024 bytes. The test confirmed eight DHCP leases on VLAN 600, 14 DNS queries and IPv4 MTU of 1,500 bytes. In each direction, the guest transferred 32,768 bytes in the sequential TCP test and 26,624 UDP bytes and 131,072 TCP bytes in the simultaneous tests.

| Round | Interface | Session / generation | DNS | Echo p50 in ms | Echo p95 in ms | Simultaneous UDP per direction in Mbit/s | Simultaneous TCP per direction in Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0.042 | 0.144 | 25.734 | 129.050 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0.047 | 0.107 | 16.699 | 99.912 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0.053 | 0.224 | 82.677 | 108.276 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0.063 | 0.205 | 62.527 | 107.047 |
| 5 | `pon0` | 2 / 10 | 1 | 0.059 | 0.203 | 46.954 | 58.770 |
| 6 | `pon0.600` | 126 / 11 | 1 | 0.053 | 0.161 | 7.279 | 111.270 |
| 7 | `pon0.600` | 127 / 12 | 1 | 0.060 | 0.181 | 9.045 | 89.723 |
| 8 | `pon0.600` | 127 / 151 | 1 | 0.294 | 0.785 | 13.814 | 13.413 |
| 9 | `pon0.600` | 128 / 152 | 1 | 3.219 | 16.873 | 0.730 | 3.254 |
| 10 | `pon0.600` | 129 / 153 | 1 | 0.082 | 0.219 | 9.592 | 62.068 |
| 11 | `pon0.600` | 130 / 154 | 1 | 0.064 | 0.178 | 11.198 | 62.924 |

The times include virtual machine scheduling and the peer's response. They do not estimate the latency or capacity of the fiber.

### Virtual bridge resumption

The [isolated test](../../../openwrt/test_bridge.py) passed three times with the same image. The table shows the median of each time from the command to re-enable the interface. The simultaneous exchange ends when the test receives a frame of 1,514 bytes in each direction.

| Interface | Forwarding in ms | DHCP in ms | Simultaneous exchange in ms |
| --- | ---: | ---: | ---: |
| lan1 | 4.897 | 28.037 | 28.151 |
| lan2 | 3.181 | 25.984 | 26.120 |
| lan3 | 7.870 | 25.813 | 25.950 |
| lan4 | 2.575 | 18.821 | 18.887 |
| ap0 | 5.288 | 24.366 | 24.476 |

### Concurrent traffic during the drops

Each active interface sent 48 frames to **each one** of the others. A barrier synchronized the senders in four bursts. The test verified the bytes and the order per path, rejected extra copies and kept listening on `pon0` and on the disabled interface. It also checked the packet, byte, error and drop counters at both ends of each active virtual pair. The counters include other protocols, so they serve as a floor for packets and bytes. The exact count uses the test frames.

| State | Paths | Frames | Bytes per port and direction | 1st test in ms | 2º em ms | 3º em ms | Median in Mbit/s per port and direction |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Before the drops | 20 | 960 | 131,072 | 4.851 | 9.467 | 29.009 | 110.8 |
| lan1 down | 12 | 576 | 98,304 | 2.543 | 9.374 | 5.437 | 144.6 |
| lan2 down | 12 | 576 | 98,304 | 4.784 | 3.416 | 7.080 | 164.4 |
| lan3 down | 12 | 576 | 98,304 | 2.646 | 5.162 | 8.456 | 152.3 |
| lan4 down | 12 | 576 | 98,304 | 4.819 | 4.927 | 4.874 | 161.3 |
| ap0 down | 12 | 576 | 98,304 | 10.963 | 3.706 | 4.075 | 193.0 |
| After the resumptions | 20 | 960 | 131,072 | 24.399 | 18.484 | 4.851 | 56.7 |

Each run delivered 4,800 of 4,800 frames in seven windows of concurrent traffic, with 2,880 during the five drops. No test frame appeared on the wrong interface. The counters of the active ends indicated no new errors or drops. The AP's Ethernet pair took part in 1,920 of those frames. The previous per-pair and sequential tests remain separate from this count.

The rate uses the bytes after the 14-byte Ethernet header and the common interval up to the last reception. It includes PC scheduling, synchronization and processing in Python. It is a reference for repeating this virtual test. LAN negotiation, the board DMA and the radio remain unmeasured in this version.

### How to check without accessing the board

To reproduce the transmission checks with an already built tree, run `python3 -B openwrt/gpon/test_shared.py` with `UF_QEMU_MIPS` pointing to the static emulator. For the bridge and controller tests, see the [execution guide](../../../openwrt/README.md).

At the repository root, with both ZIP files present, run the following commands.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-24b6e91e.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-24b6e91e.zip --json
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --artefatos
```

## Artifacts

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` in this version's kit | 4135047 | `a97ab2fb4acf16ea4730320a76bf7fb11f16faab6d23db2c313cde2662d9538a` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-24b6e91e.zip` | 4273227 | `f1b55c3ace82403b4fe8ad1c7335380298ae7e8f7939f4c77b92f3deef1dff74` |
| `artifacts/QEMU-24b6e91e.zip` | 10966 | `3e5185831be83be53454b71398cfb392fb947cec6059907cd15365e84f8d47ac` |
| [gpon/exemplo-trafego.json](../../../openwrt/gpon/exemplo-trafego.json) | 19616 | `b5d763df338ba3560672e24c75bb52794b48a166cba5d0f5d05cb115ad2b2623` |
| [gpon/exemplo-protecao.json](../../../openwrt/gpon/exemplo-protecao.json) | 3931 | `bf068462a7224974bf9d1d358893ef0b3250ce0618337ce2b20038a34c50859f` |

The kernel notes have SHA-256 `03081e597f9996272c1ce02aa823ee2cf14e28751c34b63aa133b13e3aba6332`. The kit includes the traffic records and the fictitious protection example. The recovery ZIP is separate.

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
| [GPON-09](../../planning/BACKLOG.md#gpon-09) | PC and QEMU · The comparator checked 30 fictitious protection events. The virtual controller blocked a new startup after uncertain shutdown. |
| [GPON-10](../../planning/BACKLOG.md#gpon-10) | PC and emulated MIPS · 30 invalid combinations of devices and properties rejected. QEMU · Four invalid I²C bindings, seven contentions for the segment and 24 invalid SMBus completions rejected. |
| [GPON-11](../../planning/BACKLOG.md#gpon-11) | PC and emulated MIPS · 644 invalid application counts rejected on each architecture. QEMU · Four partial applications stopped before the reread. |
| [GPON-12](../../planning/BACKLOG.md#gpon-12) | PC · Fictitious power levels with a maximum error of 0.3 dB in RX and 0.2 dB in TX. Limits and LOS checked. |
| [GPON-13](../../planning/BACKLOG.md#gpon-13) | QEMU · 24 failures after reset rejected before O2. Physical reference pending. |
| [GPON-14](../../planning/BACKLOG.md#gpon-14) | CPU simulation · Clock and reset sequence with artificial controls checked. |
| [GPON-15](../../planning/BACKLOG.md#gpon-15) | QEMU · LOS, LOF and LOM alarms and five interrupt route failures exercised. |
| [GPON-16](../../planning/BACKLOG.md#gpon-16) | PC and emulated MIPS · 1,026 TX formats with 128 changes per format. QEMU · 159 altered returns rejected per traffic type, two intact returns accepted and 1,980-byte RX. |
| [GPON-17](../../planning/BACKLOG.md#gpon-17) | PC and emulated MIPS · 36,720 TX queue configurations and 1,893,120 mismatches detected per architecture. RX · 384 status reads, 33 holds and 4,088 late completions. QEMU · NAPI, IRQ and stop simulated. |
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
