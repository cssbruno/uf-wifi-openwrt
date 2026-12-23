# UF-WIFI rev. A · Memory and configuration of OMCI reception

**RAM 5f7b69aa · 22 December 2026** · [Backlog](../../planning/BACKLOG.md) · [Roadmap](../../planning/ROADMAP.md) · [Readiness matrices](../../bench/PREPARATION.md)

The new image protects the memory areas used in OMCI reception. The [controller](../../../openwrt/gpon/rtl9607c_controller.c) compares two readings of the ring before processing each request and another two before sending the response. In the four sessions in which QEMU altered one of these readings, the controller stopped the session without publishing the response.

**The physical GPON connection remains unproven. Keep the fiber disconnected.** Still missing are the electrical control of the transceiver, the physical signals and queues of the GMAC, the board scheduler and registration on a test OLT. This step used the PC, emulated MIPS and QEMU without an external interface. There was no access to the board, the physical serial port or the flash. The last documented installed image remains `9c457380`.

## GPON-01 and GPON-02 · Port check on the PC

The [terminal](../../../scripts/console.py) and the diagnostics use the same [port occupancy query](../../../openwrt/boot.py). The test simulated lack of permission, a busy port, an unexpected return, error output, a missing tool, delay and a change of the adapter's target. An inconclusive query prevented opening in the terminal, in the RAM loader, in the boot observer and in the AP maintenance and activation tools. The six terminal tests also passed in the copy extracted from the kit. The query by itself does not reserve the port. Exclusive access and the legibility of the U-Boot and Linux phases remain pending on the bench.

## GPON-16 · Check descriptors with local files

The [comparator](../../../openwrt/omci_descriptors.py) verifies the [synthetic example](../../../openwrt/gpon/exemplo-descritores.json) at four points. It checks the ring capacity, the two readings of the configuration, the control words when the CPU publishes the descriptor and the return of ownership by the GMAC. With the service and queue records, it also compares the session, the OMCC GEM port, the source and the management SID.

| Direction and format | Position in the example | OMCI bytes | Check |
| --- | ---: | ---: | --- |
| Basic RX | 0 of 8 | 48 | Reason 229, port 5, SID 64 and whole message |
| Basic TX | 0 of 16 | 48 | Queue 4, command 1 and words preserved on return, except OWN |
| Extended RX | 7 of 8 | 1,980 | End of ring, maximum length and capacity after the offset |
| Extended TX | 15 of 16 | 22 | End of ring and response size independent of the request |

The [comparator test](../../../openwrt/test_offline.py) compiled the [DMA](../../../openwrt/gpon/rtl9607c_dma.h) and [forwarding](../../../openwrt/gpon/rtl9607c_data.h) functions on the PC. For each sample, the test altered one bit at a time on publication and on return. The 896 decisions and the eight intact cases matched the C code. The RX model ignores some bits outside the classification and error masks. In TX, any additional change on return invalidates the descriptor.

The file contains control words in CPU order. The statements about the mapping, message integrity and FCS depend on independent observation. The example contains no DMA addresses or packet contents. The GMAC write format, the function of TX bit 27 and the physical handling of integrity remain open.

## GPON-17 · RX memory retention

The controller stores the identity of the ring and of the two memory areas, the DMA bases, the number of positions, the stride and the offset. Startup, processing by NAPI and handover of the memory depend on this binding. The owner and the association are checked before and after waiting for the stop. A change keeps the memory reserved. NAPI verifies the index before using the position.

On the PC and on emulated MIPS, the [ring test](../../../openwrt/gpon/test_omcc_ring.c) altered each of the 128 configuration bits on each reading. On each architecture, the controller also rejected eight omitted fields, four return failures, two changes during the reading and 18 memory or configuration replacements, including during the wait for the stop. The test repeated 384 admission, mask and activity observations, 33 holds and 4,088 late completions.

## GPON-21 · Failure during request processing

The [guest](../../../openwrt/gpon/vm/guest_activation.h) injected an OMCI Set request into the receive ring and waited for NAPI. Each case below started in a different session. The synchronization column shows the value observed when the [reading was altered](../../../openwrt/gpon/vm/fixture.c).

| Moment | Reading | Altered field | MIB synchronization | Responses published |
| --- | ---: | --- | ---: | ---: |
| Before applying the request | 1 | Base | 0 | 0 |
| Before applying the request | 2 | Positions | 0 | 0 |
| Before the response | 1 | Stride | 41 | 0 |
| Before the response | 2 | Offset | 41 | 0 |

In the last two cases, the MIB had already changed when the failure came. In the four sessions, the withdrawal zeroed the synchronization, the identifier of the last response stayed the same and the controller did not trigger the TX queue. The full run recorded 71 entries into O5, including 65 management channel failure tests. At the end, the counters showed 56 requests received and 39 responses completed. The tests include deliberate failures and session withdrawals.

## GPON-18 and GPON-24 · Reservation record

The [queue capture](../../../openwrt/gpon/exemplo-filas.json) came from the virtual device during session 2, revision 4, generation 9. The [comparator](../../../openwrt/queue_routes.py) uses the offer and the binding to select the second of the three routes. SIDs 53 and 87 must persist during the six observations. SIDs 57 and 88 belong to another route and cannot replace the offered one. The proof of the reservation is valid only for the in-memory model.

| Stage | RX e TX | Instant on the guest monotonic clock in ns |
| --- | --- | ---: |
| Reservation | Closed | 76198427258 |
| Programming | Closed | 76198564484 |
| Check | Closed | 76198583556 |
| Publication | Open | 76198602370 |
| Supervision | Open | 146287769791 |
| Stop | Closed | 146288783240 |

The verifier compares the publication and stop window with the network events. The path and DNS records on the `pon0`, `pon0.600` and `pon0.303` interfaces fell within it. Generation 10 only started the traffic tests after generation 9 stopped. The timestamps include the cost of emulation and do not serve to define hardware deadlines.

## Local validation

| Environment | Result |
| --- | --- |
| RAM image | Identical rebuild with `bash openwrt/build.sh --recheck`. MIPS kernel of 9,277,952 bytes, 459 entries in the initramfs and DTB of 9,511 bytes. The tree's compiler still emits the inherited `unit_address_vs_reg` warning at `/soc`. |
| PC | 266 tests in the full suite and 244 in the quick one, with cases in common. Both check the management DMA history, including counts of missing or improper responses after withdrawal. |
| Backlog | Nine checker tests passed. The four tables of queues, traffic, interrupts and OMCI counters were compared with the exported values, including units and order of the rounds. The check included the 20 CSV columns, the linking of the 29 items to the seven stages, the dependencies and the local links of the backlog. The kernel identification was also compared with the report and with the three simulated reads. |
| Memory | Eight C tests passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer on the PC, with read-only sources and an isolated network. |
| PC and emulated MIPS | The [shared test](../../../openwrt/gpon/test_shared.py) checked the queues and the rings, 30 I²C route failures, 644 invalid profile application counts and the OMCI sequences of 13 and 42 requests. Each architecture tested 12 creation and removal orders and 20 expected rejections. |
| MIPS on isolated network | 38 tests of Wi-Fi, GPON, VLAN and LuCI. The virtual bridge delivered per run 480 sequential frames, 1,920 in the set of per-pair tests and 4,800 with the concurrent senders, without copies to the PON. The AP's Ethernet pair represents the bridge. There was no measurement of the radio. |
| QEMU | The [test](../../../openwrt/gpon/test_vm.py) finished with `UF_ONU_VM_OK`. Reprocessing the record reproduced exactly the queue and traffic records and the recovery ZIP. |
| Kit | Two generations produced identical files. After extraction, the 66 files, the manifest, the individual comparisons, the complete series and the kit examples were checked. The comparison with the previous series rejected the ZIP replacement. |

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
| Signal | 6 → 7 | 130 → 131 | 11 → 12 | 3.313 | 10.105 |
| Power | 8 → 9 | 131 → 132 | 209 → 210 | 2.055 | 9.989 |
| Isolation | 9 → 10 | 132 → 133 | 210 → 211 | 2.046 | 9.228 |
| Supervision deadline | 10 → 11 | 133 → 134 | 211 → 212 | 2.049 | 8.666 |

The intervals start at the failure request. Closing ends when the interface becomes inactive and resumption ends after the 1,472-byte UDP exchange. In each failure there was one pending TX data descriptor, one frame dropped without service and one residual IPv4 address. The new generation waited for the address to be removed.

### Traffic in the guest

The 11 rounds delivered 352 of 352 UDP echoes of 1,024 bytes. The test confirmed eight DHCP leases on VLAN 600, 14 DNS queries and IPv4 MTU of 1,500 bytes. In each direction, the guest transferred 32,768 bytes in the sequential TCP test and 26,624 UDP bytes and 131,072 TCP bytes in the simultaneous tests.

| Round | Interface | Session / generation | DNS | Echo p50 in ms | Echo p95 in ms | Simultaneous UDP per direction in Mbit/s | Simultaneous TCP per direction in Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0.049 | 0.097 | 49.308 | 96.341 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0.054 | 0.102 | 20.009 | 121.661 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0.052 | 0.152 | 82.168 | 127.629 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0.052 | 0.145 | 47.056 | 112.950 |
| 5 | `pon0` | 2 / 10 | 1 | 0.042 | 0.093 | 93.452 | 132.962 |
| 6 | `pon0.600` | 130 / 11 | 1 | 0.052 | 0.139 | 18.990 | 126.186 |
| 7 | `pon0.600` | 131 / 12 | 1 | 0.051 | 0.115 | 32.241 | 125.926 |
| 8 | `pon0.600` | 131 / 209 | 1 | 0.048 | 0.148 | 15.778 | 113.680 |
| 9 | `pon0.600` | 132 / 210 | 1 | 0.053 | 0.132 | 16.311 | 59.133 |
| 10 | `pon0.600` | 133 / 211 | 1 | 0.046 | 0.109 | 9.327 | 137.480 |
| 11 | `pon0.600` | 134 / 212 | 1 | 0.055 | 0.162 | 9.595 | 105.489 |

The times include virtual machine scheduling and the peer's response. They do not estimate the latency or capacity of the fiber.

### Virtual bridge resumption

The [isolated test](../../../openwrt/test_bridge.py) passed three times with the same image. The table shows the median of each time from the command to re-enable the interface. The simultaneous exchange ends when the test receives a frame of 1,514 bytes in each direction.

| Interface | Forwarding in ms | DHCP in ms | Simultaneous exchange in ms |
| --- | ---: | ---: | ---: |
| lan1 | 2.342 | 25.008 | 25.063 |
| lan2 | 4.823 | 26.083 | 26.133 |
| lan3 | 2.740 | 26.153 | 26.217 |
| lan4 | 4.783 | 29.225 | 29.289 |
| ap0 | 4.567 | 27.412 | 27.469 |

### Concurrent traffic during the drops

Each active interface sent 48 frames to **each one** of the others. A barrier synchronized the senders in four bursts. The test verified the bytes and the order per path, rejected extra copies and kept listening on `pon0` and on the disabled interface. It also checked the packet, byte, error and drop counters at both ends of each active virtual pair. The counters include other protocols, so they serve as a floor for packets and bytes. The exact count uses the test frames.

| State | Paths | Frames | Bytes per port and direction | 1st test in ms | 2º em ms | 3º em ms | Median in Mbit/s per port and direction |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Before the drops | 20 | 960 | 131,072 | 6.539 | 5.898 | 5.333 | 177.8 |
| lan1 down | 12 | 576 | 98,304 | 3.265 | 4.509 | 4.085 | 192.5 |
| lan2 down | 12 | 576 | 98,304 | 3.818 | 4.741 | 3.953 | 199.0 |
| lan3 down | 12 | 576 | 98,304 | 3.717 | 4.751 | 3.707 | 211.6 |
| lan4 down | 12 | 576 | 98,304 | 4.830 | 4.022 | 3.502 | 195.5 |
| ap0 down | 12 | 576 | 98,304 | 4.900 | 3.643 | 3.737 | 210.5 |
| After the resumptions | 20 | 960 | 131,072 | 6.766 | 4.392 | 4.253 | 238.7 |

Each run delivered 4,800 of 4,800 frames in seven windows of concurrent traffic, with 2,880 during the five drops. No test frame appeared on the wrong interface. The counters of the active ends indicated no new errors or drops. The AP's Ethernet pair took part in 1,920 of those frames. The previous per-pair and sequential tests remain separate from this count.

The rate uses the bytes after the 14-byte Ethernet header and the common interval up to the last reception. It includes PC scheduling, synchronization and processing in Python. It is a reference for repeating this virtual test. LAN negotiation, the board DMA and the radio remain unmeasured in this version.

### How to check without accessing the board

To reproduce the service and ring withdrawal tests with an already built tree, run `python3 -B openwrt/gpon/test_shared.py` with `UF_QEMU_MIPS` pointing to the static emulator. For the bridge and controller tests, see the [execution guide](../../../openwrt/README.md).

At the repository root, with both ZIP files present, run the following commands.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-5f7b69aa.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-5f7b69aa.zip --json
python3 -B openwrt/offline.py --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --filas openwrt/gpon/exemplo-filas.json --wan openwrt/gpon/exemplo-wan.txt --descritores-omci openwrt/gpon/exemplo-descritores.json --json
python3 -B openwrt/offline.py --matriz-lan openwrt/gpon/exemplo-lan.json --json
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --artefatos
```

## Artifacts

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` in this version's kit | 4138343 | `ea8b1eea01d7b43ff8d29f5735367b22236e4e6ee3451bd45948f0211130cca5` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-5f7b69aa.zip` | 4288047 | `4b30ea839c45ec0268b519c1dc323fc0eed9b0b70785a0073934b18fa285ac78` |
| `artifacts/QEMU-5f7b69aa.zip` | 10966 | `d26983a63aa71248bc265afb7a672d24c30d6cd767ab3225007efa2f44c0f6e4` |
| [gpon/exemplo-trafego.json](../../../openwrt/gpon/exemplo-trafego.json) | 19597 | `f397395d536112133dd76821ec718bda658f8d27fbd5794b215223e66b3ffaea` |
| [gpon/exemplo-protecao.json](../../../openwrt/gpon/exemplo-protecao.json) | 7290 | `a0fca5550336fbce8bca2bf46ea4b15c5091dce6edfecd031cb07e330136f2d4` |
| [gpon/exemplo-filas.json](../../../openwrt/gpon/exemplo-filas.json) | 3644 | `304f25ecfb15268f5172a54e87897e1e13785708d5cee6e2a822a7d26c169e6b` |
| [gpon/exemplo-descritores.json](../../../openwrt/gpon/exemplo-descritores.json) | 2144 | `2ec8397b5416e2bb423a84904bd388d7df2de9996f9032b48aee982524995fd6` |

The kernel notes have SHA-256 `9058d271465dfae45a334f57eb9a2a1cea988b5abf6cab3f754b848cde23a792`. The kit includes the traffic and queue records and the synthetic protection and OMCI descriptor examples. The recoveries ZIP is separate.

## Coverage by item

The [29 items](../../planning/BACKLOG.md) remain open. Each row identifies the scope of the available evidence.

| ID | Result |
| --- | --- |
| [GPON-01](../../planning/BACKLOG.md#gpon-01) | PC · With the simulated adapter, the terminal rejected a mismatched selector, port change, lack of permission, busy port and inconclusive query. The diagnostics and the utilities stopped the operation on error. No real port was queried. |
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
| [GPON-16](../../planning/BACKLOG.md#gpon-16) | PC and emulated MIPS · 1,026 TX formats with 128 alterations per format. QEMU · 159 altered returns rejected per traffic type, two intact returns accepted and 1,980-byte RX. PC · Comparison with the driver on four synthetic descriptors, eight intact controls and 896 one-bit alterations. |
| [GPON-17](../../planning/BACKLOG.md#gpon-17) | PC and emulated MIPS · 36,720 TX configurations and 1,893,120 mismatches per architecture. RX · Two passes of 128 bits, eight omissions, 18 memory or configuration replacements, 384 state readings, 33 holds and 4,088 late completions. QEMU · Four configuration failures during an OMCI request prevented the response. |
| [GPON-18](../../planning/BACKLOG.md#gpon-18) | QEMU · Four offers without authorization, 95 queue read failures, three incorrect reservations and 39 failures before publication rejected. Six readings from reservation to stop. PC and emulated MIPS · 19 withdrawal cases per architecture. |
| [GPON-19](../../planning/BACKLOG.md#gpon-19) | PC · The three fictitious routes in the queue file matched the table in the guest's C code. Real OLT profile pending. |
| [GPON-20](../../planning/BACKLOG.md#gpon-20) | PC · Record format tested with attenuation and the ability to measure bursts declared in fictitious data. |
| [GPON-21](../../planning/BACKLOG.md#gpon-21) | QEMU · 71 automatic entries into O5, including 65 management channel failure tests. One of them simulated a pending response with no position in the GMAC ring. PC and emulated MIPS · 70 invalid readings rejected during the check of the simulated assignment. |
| [GPON-22](../../planning/BACKLOG.md#gpon-22) | PC · Simulated request in O5, provider failure and handling without repetition tested. Real method undefined. |
| [GPON-23](../../planning/BACKLOG.md#gpon-23) | PC and emulated MIPS · The 13 and the 42 OMCI requests matched the C code. The 12 creation and withdrawal orders and the 20 expected rejections were checked per architecture. |
| [GPON-24](../../planning/BACKLOG.md#gpon-24) | PC and QEMU · Six queue readings compared with the offer. Three rounds of traffic within the first grant, 45 GEM read failures rejected and eight virtual observations in clear mode checked. |
| [GPON-25](../../planning/BACKLOG.md#gpon-25) | QEMU · 352 of 352 UDP echoes and IPv4 MTU of 1,500 bytes. In the 11 rounds, each direction transferred 32,768 TCP bytes in sequence and 131,072 in the simultaneous test. |
| [GPON-26](../../planning/BACKLOG.md#gpon-26) | QEMU and emulated MIPS · Eight leases on VLAN 600 and 14 DNS queries with confirmed source and return interface. Old IPv4 blocked on pon0 and five VLANs. |
| [GPON-27](../../planning/BACKLOG.md#gpon-27) | QEMU · Four timed withdrawals and resumptions. Each resumption confirmed two OMCI requests and two responses. The bindings, the WAN and the counters matched the traffic rounds. |
| [GPON-28](../../planning/BACKLOG.md#gpon-28) | Isolated bridge · Per test, the AP peer took part in 192 frames in sequence, 768 per pair and 1,920 with concurrent senders. It recovered DHCP and traffic. Radio without a physical test. |
| [GPON-29](../../planning/BACKLOG.md#gpon-29) | PC · 66-file kit reproduced and checked. The local check cross-checked eight artifacts. The 29 physical criteria remain open. |
