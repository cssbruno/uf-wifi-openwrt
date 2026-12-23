# UF-WIFI rev. A · Offline test of image 2dbadb40

**Result of 22 December 2026** — the virtual GMAC prevented a new session from reusing the same flow and the same VLAN with an old transmission pending. The image was compiled for MIPS. The DMA test ran on a Linux x86-64 kernel in QEMU with the driver's common code and a simulated device. The board, the physical serial, the flash, the fiber and the OLT were left out of the test.

## What changed in stages 16 to 18, 24 and 27

The `pon0` driver delivers PON frames directly to the GMAC DMA producer after validating the session and preparing the frame. The lower LAN queue does not retain these packets. The generation stays in CPU memory, outside the transmitted frame. The copper queue remains separate and the GMAC preserves space for eight OMCI responses.

On every service change, the driver revokes the old generation. If the DMA still holds a buffer, the new reservation waits before changing the flow and VLAN tables. Exhaustion of the attempts invalidates the offer. The deadline supplied by the scheduler limits the wait for a valid completion. Even after this deadline, the driver only frees the buffer when the descriptor is returned or after the engine is confirmed stopped.

## Artifacts

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| RAM image in the historical kit (`artifacts/UF-WIFI-RAM-2dbadb40.zip`) | 4,128,695 | `1afe8e1e443e47a4704cb8d5522dd7005fb243a185558f986fc34c164ab0973a` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9,511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| RAM kit (`artifacts/UF-WIFI-RAM-2dbadb40.zip`) | 4,222,636 | `6d42150d4b6db28a4c5435d075cd2d11eec79ccb45f4311b2784753fb15347b2` |

The rebuild produced the same image, the same device tree and the same manifest. The compiler warning remains about the `/soc` node, which has the `reg` or `ranges` property without an address in its name. Two generations of the kit produced identical ZIPs. The check of the 48 extracted files passed. The verifier rejected a copy of the image with one bit altered.

## Coverage

| Test | Result |
| --- | --- |
| PC | 190 full tests and 168 in the quick suite, with overlap. The C tests for core, activation, channel and storage also passed with memory and undefined behavior checks. |
| MIPS and bridge | 38 MIPS tests, including LuCI. The separate test of DHCP, drop and return of four virtual links, AP pair and PON isolation passed. |
| Data admission | 128 SIDs, 256 destination masks, 64 one-bit alterations in the tag, 4,096 VLAN IDs and size limits. |
| Virtual activation | Five automatic entries into O5, nine TO1 expirations, 3 events handled by the monitor and five interrupt failures. |
| Management DMA | 49 requests admitted and 37 completions confirmed. Two waits for space, nine discards due to revision, two recoveries without IRQ and two expired deadlines. |
| Data DMA | 894 publications, 886 valid completions, eight discards, nothing pending before the final withdrawal. One attempt with a full queue and four injected failures. |
| Service | Seven readings of the binding and eleven of the protection. The three recovery sequences indicated encryption without confirmation before and after the failure. |

### Why there were eight discards

In the test with SID 87 and VLAN 600, seven frames occupied all the Ethernet slots of the 16-position ring. The OMCI response still entered the queue. The test caused five data discards, one from a generation change, one from a transmit command failure, one from an address change and two from expired deadlines. The monitor detected one of the deadlines behind a LAN frame. The driver detected the other when recovering the descriptor.

The other three occurrences came from the failures below. Each sample during the interruption had exactly one data descriptor pending. On reactivation, the discard counter increased by one, with no advance in publications or completions during the pause.

| Failure in O5 | During the interruption | Before resuming traffic |
| --- | --- | --- |
| Loss of signal | Service withdrawn with data and OMCI pending | Late return rejected and new provisioning |
| Loss of power confirmation | Protection triggered without a GPON alarm | Cancellation after the virtual engine was confirmed stopped |
| Port 5 on reserved VLAN 4084 | Audit withdrew the service and preserved another owner's entry | Virtual owner fixed the table and the controller discarded the old transmission |

In each failure, VLAN 600 was disabled, the route left the table and UDP delivery stopped in both directions. The virtual stacks reused the test ports after the new registration and the reopening of the VLAN.

## Measurements in QEMU

The ten rounds used two isolated Linux stacks, twice on `pon0`, once on `pon0.303` and seven times on `pon0.600`. Each round checked MTU, temporary route, local DNS and administration isolation.

| Measurement | Result of this run |
| --- | --- |
| 1,024-byte UDP | 320 responses to 320 transmissions, with content check |
| Round-trip time per round | Median of 0.040 to 0.054 ms. 95th percentile of 0.094 to 0.164 ms |
| TCP | 327,680 bytes per direction. Aggregate goodput of 44.07 Mbit/s outbound and 181.17 Mbit/s inbound |

The measurements include virtual machine scheduling. The sample does not allow estimating the performance of the board, the fiber or the radio.

## Check without USB

Run the commands in the folder extracted from the kit.

```sh
sha256sum -c SHA256SUMS
sh onu-id offline --recuperacao openwrt/gpon/exemplo-recuperacao.json --json
```

The [guide](../../bench/BENCH-GUIDE.md) describes the fictitious example and the `uf-gpon data` readings. The v2 format detected an improperly preserved pending item in each tampered scenario. Reading the previous v1 format remains available without this check.

## Limits and return

The [29 bench checks](../../planning/ROADMAP.md) remain open. Still missing are the identification and electrical control of the transceiver, calibration, the physical optical path, integration of the burst scheduler and interrupts, validation of the GMAC and switch, and registration on the authorized OLT. The physical deadlines require measurements. Transmission control and virtual counters do not prove power, optical reception or encryption negotiation. Keep the fiber disconnected.

The last known installed version is `9c457380`. The board underwent no change in this test. After a future test in RAM, it will still be necessary to verify the return to the installed version and check the profile and the LAN.
