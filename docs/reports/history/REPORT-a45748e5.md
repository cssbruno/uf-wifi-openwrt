# UF-WIFI rev. A · Settling and cutoff of optical power

**RAM a45748e5 · 22 December 2026** · [Backlog](../../planning/BACKLOG.md) · [Roadmap](../../planning/ROADMAP.md) · [Readiness](../../bench/PREPARATION.md)

The [controller](../../../openwrt/gpon/rtl9607c_controller.c) now requires two additional limits from the board implementation. The first defines how long to wait after confirming power. The second limits the stop up to the last reading that confirms the cutoff. The code rejects automatic preparation when either time is missing or when settling takes up the whole startup deadline.

**The physical GPON connection is still pending. Keep the fiber disconnected.** This validation used the PC, emulated MIPS and QEMU without an external interface. There was no access to the board, the physical serial port or the flash. The last documented installed image remains `9c457380`. Still missing are the electrical identification of the revision, transceiver control, the physical queues and interrupts, the scheduler and registration on a test OLT.

## GPON-09 and GPON-11 · Controller sequence

1. Before requesting power, the controller confirms the TX inhibit, reads the absence of power and checks the inhibit again. If this sequence fails, the controller releases the bus reference without requesting power.
2. The global deadline starts before the power command. The [settling interval](../../../openwrt/gpon/rtl9607c_rxtx.c) starts after the first independent confirmation of power. Between the inhibit and power checks, the controller requests waits of up to one millisecond. The last check must finish before the global deadline. The profile check only starts after this stage.
3. The stop measures the time from entry into the routine, including closing admission and blocking the interrupt when there is an active session. Even if the time has already run out or the inhibit is uncertain, the controller requests the cutoff. It checks power off, the inhibit and power off again. A failure or excessive delay blocks a new connection to the controller and preserves the first recorded cause.

Linux may take a while to resume the task or be left waiting for an operation of the party responsible for the board. The clock detects a late return. Continuous protection requires an independent electrical interlock and specific limits for each operation. The simulation times do not define these limits.

The [controlled clock test](../../../openwrt/gpon/test_supply.c) ran the image's functions recompiled for PC and MIPS. On each architecture, 28 settling cases and 28 shutdown cases passed. The checks include a short or long wait, a stopped or backward-running clock, loss of signal at each sample, failure when requesting the cutoff, exact deadline and excess of one nanosecond. Late returns blocked reuse even when both readings indicated power absent.

The [guest](../../../openwrt/gpon/vm/fixture.c) rejected three invalid timing configurations before energizing the model. Loss of inhibit before the request, loss of the return during the wait, expiry of the startup and loss of inhibit at the end of the wait prevented calibration. In three of these failures the model was already energized and confirmed the cutoff twice. The first case ended before the power request.

## GPON-09 · How to interpret the timings

The [v3 example](../../../openwrt/gpon/exemplo-protecao.json) contains seven attempts and 73 **fictitious** events. The [comparator](../../../openwrt/measurements.py) includes the uncertainty of both ends of each interval. On failure, the total time starts at the observed failure. The controller time starts on entry into the stop routine. Both end at the second confirmation of the cutoff. The startup maximums cover the milestones of each attempt up to the event preceding the stop.

| Fictitious test | Events | Minimum settling in µs | Maximum startup in µs | Maximum total shutdown in µs | Maximum controller stop in µs |
| --- | ---: | ---: | ---: | ---: | ---: |
| `partida` | 9 | 71 | 129 | 35 | 35 |
| `reset` | 11 | 71 | 179 | 35 | 35 |
| `erro_i2c` | 9 | 71 | 129 | 54 | 35 |
| `perda_alimentacao` | 9 | 71 | 129 | 54 | 35 |
| `dma_antes_reset` | 10 | 71 | 154 | 36 | 30 |
| `dma_apos_reset` | 12 | 71 | 189 | 36 | 30 |
| `dma_antes_o2` | 13 | 71 | 202 | 36 | 30 |

The [timing matrix](../../../openwrt/test_offline.py) checked 396 combinations of limits with these same records. Twenty simultaneously met the controller constraints, the fictitious documented limits and the adjusted measurements. The other 376 showed mismatches.

In the I²C error, 19 µs elapsed between the failure and the entry into the simulated stop. Measuring only the controller time would omit this stretch. The previous formats remain readable and contain a single confirmation of the cutoff. The [guide](../../bench/BENCH-GUIDE.md) describes the units and the independent records.

## GPON-29 · Recorded attempts

The [history of this round](ATTEMPTS-a45748e5.csv) contains 38 records for the 29 items. The result of each row is valid for the environment and the limit indicated. The 30 passes correspond to local checks. The next action column records the work that is still pending.

| Test environment | Passed | Failed | Inconclusive | Not applicable |
| --- | ---: | ---: | ---: | ---: |
| PC | 13 | 0 | 5 | 0 |
| Emulated MIPS | 5 | 0 | 0 | 0 |
| QEMU | 12 | 1 | 2 | 0 |

The five pending conclusions on the PC involve transceiver identification, the OLT profile, bench assembly, additional authentication and the radio scope. The first two QEMU runs ended with code 143 before completion and remain inconclusive. The third failed when injecting the loss of isolation. The log showed a protocol error at event 34, without detailing which internal check failed.

The previous test assumed that waiting for the kernel worker guaranteed the completion of an audit. The worker may reschedule the operation when another process holds the RTNL lock. The [updated test](../../../openwrt/gpon/vm/fixture.c) forces a deferral under RTNL. It checks that the frame and the cursor stayed put and allows up to eight calls while both remain the same. The first effective pass must withdraw the service immediately. The test also distinguishes preparation, stop, isolation and reception errors. This change does not prove the cause of the earlier failure.

In the fourth run, the guest completed the tests and logged `UF_ONU_VM_OK` and the shutdown. The outer process ended with code 143 before exporting the files. The `--replay` option of the [QEMU verifier](../../../openwrt/gpon/test_vm.py) checked the header, the image identity, the original path of the log and the guest termination. The full checks reproduced the traffic and queue files and the ZIP of the four recoveries byte for byte. Nine inconsistent cases were rejected before export. The partial captures were left out of the comparisons.

The [template of the 29 items](../../planning/ATTEMPTS.csv) contains the acceptance criteria and the expected data. The result fields are empty. The [verifier](../../../scripts/check_backlog.py) keeps the totals separate by environment and result. An attempt passed in simulation does not close a physical requirement.

## GPON-18 and GPON-24 · Reservation record

The [queue capture](../../../openwrt/gpon/exemplo-filas.json) came from the virtual device during session 2, revision 4, generation 9. The [comparator](../../../openwrt/queue_routes.py) selected the second of the three routes by the offer and the binding. The `v3` format tracks activity per direction in the six observations. The previous `v2` format is still accepted for the sequence and admission, with `drenagem_conferida` equal to `false`.

| Stage | RX and TX admission | RX engine | TX engine | Instant on the guest monotonic clock in ns |
| --- | --- | --- | --- | ---: |
| Reservation | Closed | Idle | Idle | 92642513525 |
| Programming | Closed | Idle | Idle | 92642644211 |
| Check | Closed | Idle | Idle | 92642682284 |
| Publication | Open | Idle | Idle | 92642694860 |
| Supervision | Open | Idle | Idle | 160479150977 |
| Stop | Closed | Idle | Idle | 160480159250 |

Each read describes the instant of the observation. An idle engine in the sample does not mean absence of traffic throughout the interval. The records of the first three rounds and of the DNS queries on the `pon0`, `pon0.600` and `pon0.303` interfaces fell between the opening and the stop. Generation 10 started its traffic tests after generation 9 stopped.

## Local validation

| Environment | Result |
| --- | --- |
| RAM image | Identical rebuild with `bash openwrt/build.sh --recheck`. MIPS kernel of 9,277,952 bytes, 459 entries in the initramfs and DTB of 9,511 bytes. The tree's compiler still emits the inherited `unit_address_vs_reg` warning at `/soc`. |
| PC | 271 tests in the full suite and 249 in the quick one, with cases in common. Both suites include 12 protection tests and the reading of the previous formats. |
| Backlog | 15 verifier tests passed. The six tables of history, protection, queues, traffic, interrupts and OMCI counters were compared with the exported values, including units and round order. Another three tests verified the recovery of an interrupted export. The check included the 20 CSV columns, the binding of the 29 items to the seven stages, the dependencies and the local links in the backlog. The kernel identification was also compared with the report and the three simulated readings. |
| Memory | Nine C tests passed with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer on the PC, with read-only sources and isolated network. |
| PC and emulated MIPS | The [shared test](../../../openwrt/gpon/test_shared.py) checked the queues and the rings, 30 I²C route failures, 644 invalid profile application counts and the OMCI sequences of 13 and 42 requests. Each architecture tested 12 creation and removal orders and 20 expected rejections. |
| MIPS on isolated network | 38 tests of Wi-Fi, GPON, VLAN and LuCI. The virtual bridge delivered per run 480 sequential frames, 1,920 in the set of per-pair tests and 4,800 with the concurrent senders, without copies to the PON. The AP's Ethernet pair represents the bridge. There was no measurement of the radio. |
| QEMU | The [test](../../../openwrt/gpon/test_vm.py) finished with `UF_ONU_VM_OK`. Reprocessing the record reproduced exactly the queue and traffic records and the recovery ZIP. |
| Kit | Two generations produced identical files. After extraction, the 66 files, the manifest, the individual comparisons, the complete series and the kit examples were checked. The comparison with the previous series rejected the ZIP replacement. The kit detected improper occupancy on RX and on TX at the stop and accepted the previous record without attesting to draining. |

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
| Signal | 6 → 7 | 130 → 131 | 11 → 12 | 3.479 | 11.936 |
| Power | 8 → 9 | 131 → 132 | 250 → 251 | 2.271 | 11.799 |
| Isolation | 9 → 10 | 132 → 133 | 251 → 252 | 1.919 | 10.263 |
| Supervision deadline | 10 → 11 | 133 → 134 | 252 → 253 | 1.930 | 9.509 |

The intervals start at the failure request. Closing ends when the interface becomes inactive and resumption ends after the 1,472-byte UDP exchange. In each failure there was one pending TX data descriptor, one frame dropped without service and one residual IPv4 address. The new generation waited for the address to be removed.

### Traffic in the guest

The 11 rounds delivered 352 of 352 UDP echoes of 1,024 bytes. The test confirmed eight DHCP leases on VLAN 600, 14 DNS queries and IPv4 MTU of 1,500 bytes. In each direction, the guest transferred 32,768 bytes in the sequential TCP test and 26,624 UDP bytes and 131,072 TCP bytes in the simultaneous tests.

| Round | Interface | Session / generation | DNS | Echo p50 in ms | Echo p95 in ms | Simultaneous UDP per direction in Mbit/s | Simultaneous TCP per direction in Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0.050 | 0.145 | 81.601 | 123.504 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0.052 | 0.147 | 16.733 | 94.923 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0.055 | 0.128 | 95.857 | 134.569 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0.054 | 0.124 | 9.983 | 139.415 |
| 5 | `pon0` | 2 / 10 | 1 | 0.046 | 0.098 | 73.722 | 122.061 |
| 6 | `pon0.600` | 130 / 11 | 1 | 0.051 | 0.141 | 10.108 | 119.528 |
| 7 | `pon0.600` | 131 / 12 | 1 | 0.050 | 0.132 | 95.978 | 120.731 |
| 8 | `pon0.600` | 131 / 250 | 1 | 0.049 | 0.132 | 8.287 | 131.722 |
| 9 | `pon0.600` | 132 / 251 | 1 | 0.050 | 0.131 | 14.943 | 92.078 |
| 10 | `pon0.600` | 133 / 252 | 1 | 0.046 | 0.117 | 16.676 | 100.053 |
| 11 | `pon0.600` | 134 / 253 | 1 | 0.054 | 0.124 | 16.559 | 97.782 |

The times include virtual machine scheduling and the peer's response. They do not estimate the latency or capacity of the fiber.

### Virtual bridge resumption

The [isolated test](../../../openwrt/test_bridge.py) passed three times with the same image. The table shows the median of each time from the command to re-enable the interface. The simultaneous exchange ends when the test receives a frame of 1,514 bytes in each direction.

| Interface | Forwarding in ms | DHCP in ms | Simultaneous exchange in ms |
| --- | ---: | ---: | ---: |
| lan1 | 5.380 | 23.151 | 23.286 |
| lan2 | 5.679 | 22.188 | 22.312 |
| lan3 | 6.704 | 24.832 | 24.979 |
| lan4 | 6.899 | 31.670 | 31.803 |
| ap0 | 6.153 | 20.331 | 20.454 |

### Concurrent traffic during the drops

Each active interface sent 48 frames to **each one** of the others. A barrier synchronized the senders in four bursts. The test verified the bytes and the order per path, rejected extra copies and kept listening on `pon0` and on the disabled interface. It also checked the packet, byte, error and drop counters at both ends of each active virtual pair. The counters include other protocols, so they serve as a floor for packets and bytes. The exact count uses the test frames.

| State | Paths | Frames | Bytes per port and direction | 1st test in ms | 2º em ms | 3º em ms | Median in Mbit/s per port and direction |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Before the drops | 20 | 960 | 131,072 | 10.469 | 10.382 | 10.526 | 100.2 |
| lan1 down | 12 | 576 | 98,304 | 6.201 | 6.078 | 5.661 | 129.4 |
| lan2 down | 12 | 576 | 98,304 | 7.900 | 7.039 | 6.064 | 111.7 |
| lan3 down | 12 | 576 | 98,304 | 6.961 | 7.477 | 6.514 | 113.0 |
| lan4 down | 12 | 576 | 98,304 | 7.679 | 6.512 | 6.983 | 112.6 |
| ap0 down | 12 | 576 | 98,304 | 7.143 | 7.070 | 6.248 | 111.2 |
| After the resumptions | 20 | 960 | 131,072 | 6.045 | 10.832 | 14.133 | 96.8 |

Each run delivered 4,800 of 4,800 frames in seven windows of concurrent traffic, with 2,880 during the five drops. No test frame appeared on the wrong interface. The counters of the active ends indicated no new errors or drops. The AP's Ethernet pair took part in 1,920 of those frames. The previous per-pair and sequential tests remain separate from this count.

The rate uses the bytes after the 14-byte Ethernet header and the common interval up to the last reception. It includes PC scheduling, synchronization and processing in Python. It is a reference for repeating this virtual test. LAN negotiation, the board DMA and the radio remain unmeasured in this version.

### How to check without accessing the board

To reproduce the service and ring withdrawal tests with an already built tree, run `python3 -B openwrt/gpon/test_shared.py` with `UF_QEMU_MIPS` pointing to the static emulator. For the bridge and controller tests, see the [execution guide](../../../openwrt/README.md).

At the repository root, with both ZIP files present, run the following commands.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-a45748e5.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-a45748e5.zip --json
python3 -B openwrt/offline.py --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --filas openwrt/gpon/exemplo-filas.json --wan openwrt/gpon/exemplo-wan.txt --descritores-omci openwrt/gpon/exemplo-descritores.json --json
python3 -B openwrt/offline.py --protecao openwrt/gpon/exemplo-protecao.json --json
python3 -B openwrt/offline.py --matriz-lan openwrt/gpon/exemplo-lan.json --json
python3 -B openwrt/gpon/test_replay.py
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --tentativas openwrt/history/ATTEMPTS-a45748e5.csv
python3 -B scripts/check_backlog.py --artefatos
```

## Artifacts

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` in this version's kit | 4138519 | `806ed2155db9fd9156624b19c7bee875813dacfa68a41d955f0c4bcc07e80c50` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-a45748e5.zip` | 4290376 | `12eeb4e992caa531463a5ff50f25aa385bdbad8c57cfb7f1a0be233ab2241b4d` |
| `artifacts/QEMU-a45748e5.zip` | 10966 | `b0dbfcf3445a43306d0eb6536f37ad31604b9a1dbd3bcb95bab9bce0fb24daf7` |
| [gpon/exemplo-trafego.json](../../../openwrt/gpon/exemplo-trafego.json) | 19600 | `577529b770e703c5aa9df76a74e624859122f7975d2908da9c13fc3593b865f1` |
| [gpon/exemplo-protecao.json](../../../openwrt/gpon/exemplo-protecao.json) | 8649 | `f7e24c97ec14292a21c892475605fd5193db7874ee2a442069df2bc554386ec4` |
| [gpon/exemplo-filas.json](../../../openwrt/gpon/exemplo-filas.json) | 3944 | `b50340c2f818b2ff378ac3d3e37f9689127755f73c86fb54ad903d009cbd27be` |
| [gpon/exemplo-descritores.json](../../../openwrt/gpon/exemplo-descritores.json) | 2144 | `72201683dc8ba698af6ad8b73511a805918f3ba601c8ba1280d55c5dbee02178` |

The kernel notes have SHA-256 `f725d43e3ef458c9b049216098d84be1fb9d2319eedd0079fe01846cc7d3c2fc`. The kit includes the traffic and queue records and the synthetic protection and OMCI descriptor examples. The recoveries ZIP is separate.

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
| [GPON-09](../../planning/BACKLOG.md#gpon-09) | PC and emulated MIPS · 28 settling scenarios and 28 shutdown scenarios on each architecture. PC · 73 fictitious events in seven tests with two confirmations of the cutoff. QEMU · Cutoff before NAPI removal in the four service losses. |
| [GPON-10](../../planning/BACKLOG.md#gpon-10) | PC and emulated MIPS · 30 invalid combinations of devices and properties rejected. QEMU · Four invalid I²C bindings, seven contentions for the segment and 24 invalid SMBus completions rejected. |
| [GPON-11](../../planning/BACKLOG.md#gpon-11) | PC and emulated MIPS · 644 invalid application counts rejected per architecture. QEMU · Three invalid timing configurations and four failures before calibration rejected. Four partial applications interrupted before readback. New startup blocked after an uncertain cutoff. |
| [GPON-12](../../planning/BACKLOG.md#gpon-12) | PC · Fictitious power levels with a maximum error of 0.3 dB in RX and 0.2 dB in TX. Limits and LOS checked. |
| [GPON-13](../../planning/BACKLOG.md#gpon-13) | PC and emulated MIPS · Independent deadlines checked at 25 points across five phases and 40 mode changes rejected. QEMU · Five expired deadlines, 24 failures after reset and 192 GMAC failures prevented O2. Physical reference pending. |
| [GPON-14](../../planning/BACKLOG.md#gpon-14) | PC and emulated MIPS · Three commands without a confirmed change and six unstable reset readings rejected. The self-test accepted completion on the first reading after release. |
| [GPON-15](../../planning/BACKLOG.md#gpon-15) | QEMU · LOS, LOF and LOM alarms and five interrupt path failures exercised. PC and emulated MIPS · Empty readings or readings with a positive return rejected at the nine GTC positions and the 31 preparation positions. |
| [GPON-16](../../planning/BACKLOG.md#gpon-16) | PC and emulated MIPS · 1,026 TX formats with 128 alterations per format. QEMU · 159 altered returns rejected per traffic type, two intact returns accepted and 1,980-byte RX. PC · Comparison with the driver on four synthetic descriptors, eight intact controls and 896 one-bit alterations. |
| [GPON-17](../../planning/BACKLOG.md#gpon-17) | PC and emulated MIPS · 36,720 TX configurations and 1,893,120 mismatches per architecture. RX · Two passes of 128 bits, eight omissions, 18 memory or configuration replacements, 384 state readings, 33 holds and 4,088 late completions. QEMU · Four configuration failures during an OMCI request prevented the response. |
| [GPON-18](../../planning/BACKLOG.md#gpon-18) | QEMU · Four offers without authorization, 121 queue read failures, three incorrect reservations and 39 failures before publication rejected. The four in-service activity combinations were accepted. PC and emulated MIPS · 768 admission and activity combinations and 25 withdrawal cases per architecture. |
| [GPON-19](../../planning/BACKLOG.md#gpon-19) | PC · The three fictitious routes in the queue file matched the table in the guest's C code. Real OLT profile pending. |
| [GPON-20](../../planning/BACKLOG.md#gpon-20) | PC · Record format tested with attenuation and the ability to measure bursts declared in fictitious data. |
| [GPON-21](../../planning/BACKLOG.md#gpon-21) | QEMU · 71 automatic entries into O5, including 65 management channel failure tests. One of them simulated a pending response with no position in the GMAC ring. PC and emulated MIPS · 70 invalid readings rejected during the check of the simulated assignment. |
| [GPON-22](../../planning/BACKLOG.md#gpon-22) | PC · Simulated request in O5, provider failure and handling without repetition tested. Real method undefined. |
| [GPON-23](../../planning/BACKLOG.md#gpon-23) | PC and emulated MIPS · The 13 and the 42 OMCI requests matched the C code. The 12 creation and withdrawal orders and the 20 expected rejections were checked per architecture. |
| [GPON-24](../../planning/BACKLOG.md#gpon-24) | PC and QEMU · Six queue readings with admission and activity in each direction. Three rounds of traffic within the first grant. The controller rejected 60 GEM read failures and confirmed eight virtual observations in clear mode. |
| [GPON-25](../../planning/BACKLOG.md#gpon-25) | QEMU · 352 of 352 UDP echoes and IPv4 MTU of 1,500 bytes. In the 11 rounds, each direction transferred 32,768 TCP bytes in sequence and 131,072 in the simultaneous test. |
| [GPON-26](../../planning/BACKLOG.md#gpon-26) | QEMU and emulated MIPS · Eight leases on VLAN 600 and 14 DNS queries with confirmed source and return interface. Old IPv4 blocked on pon0 and five VLANs. |
| [GPON-27](../../planning/BACKLOG.md#gpon-27) | QEMU · Four timed withdrawals and resumptions. Each resumption confirmed two OMCI requests and two responses. The bindings, the WAN and the counters matched the traffic rounds. The isolation test exercised deferral due to RTNL contention and required withdrawal on the first effective audit. |
| [GPON-28](../../planning/BACKLOG.md#gpon-28) | Isolated bridge · Per test, the AP peer took part in 192 frames in sequence, 768 per pair and 1,920 with concurrent senders. It recovered DHCP and traffic. Radio without a physical test. |
| [GPON-29](../../planning/BACKLOG.md#gpon-29) | PC · 66-file kit reproduced and checked. The verifier cross-checked eight artifacts and six tables, generated the template of the 29 criteria and separated attempts by environment and result. The 29 physical criteria remain open. |
