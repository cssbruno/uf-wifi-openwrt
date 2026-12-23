# UF-WIFI rev. A · Offline test of image c79d0149

**Result on 22 December 2026** — the RAM image passed the tests on the PC and in QEMU. The board was left out of the test. There was no access to the physical serial port, the flash, the fiber or the OLT. The last known installed version is `9c457380`.

## Checked artifacts

| Artifact | Bytes | SHA-256 |
| --- | ---: | --- |
| RAM image in the historical kit (`artifacts/UF-WIFI-RAM-c79d0149.zip`) | 4,128,007 | `9777658348aa8e47e65c00be2e1920d755713e3cec5b7ad7caf38e4a58f308c5` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9,511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| RAM kit (`artifacts/UF-WIFI-RAM-c79d0149.zip`) | 4,220,229 | `2007816d4caebff514936e7205eb2e8317196af372116d62dc026ce7a0268a3c` |

The rebuild produced the same image and the same device tree. The tree compiler kept the already existing warning that the `/soc` node has a `reg` or `ranges` property without an address in its name. Two generations of the ZIP produced identical files. The manifest of the extracted copy was checked. A copy of the image with one bit altered was rejected.

## Software coverage

| Test | Evidence |
| --- | --- |
| PC | 187 tests in the full suite. The fast suite passed 165 tests that also cover part of the same cases. |
| MIPS and local network | 38 MIPS tests. On an isolated network, DHCP, drop and return of four virtual links, the AP client and PON separation passed. |
| VLAN table | 4,096 entries examined. Five port conditions and 20 access failures injected. Removal of own entries without erasing another owner's change. |
| Virtual activation | Five automatic entries into O5, nine TO1 expiries, three events handled by the monitor and five interrupt failures. |
| Management DMA | 47 requests admitted to the queue and 35 responses with confirmed completion. Two descriptors waited for a free slot. There were nine discards due to an old revision, two recoveries without an interrupt and two expired deadlines. |
| Service | Seven service captures and eleven protection reads verified. Encryption unconfirmed in the recovery captures. |

## Recovery with connections open

| Failure simulated in O5 | During the failure | After the new activation |
| --- | --- | --- |
| Loss of signal with DMA pending | VLAN 600 deactivated, traffic stopped and route withdrawn | New OMCI provisioning and rejection of the old completions |
| Loss of transceiver power confirmation | Service unavailable and protection tripped without a GPON alarm | New generation, management queues active and traffic restored |
| Port 5 on reserved VLAN 4084 | Service withdrawn. The controller preserved the foreign entry and rejected the initial check | The virtual owner removed the entry. A new grant allowed VLAN 600 to be reopened |

In each case, the Linux stacks blocked UDP delivery in both directions and a new socket was left without a route. The application closed the test connections and reused the ports in the new session. The VLAN stayed deactivated until explicitly opened.

## Measurements inside QEMU

The ten rounds used two isolated Linux stacks. Two were on `pon0`, one on `pon0.303` and seven on `pon0.600`. All of them verified MTU, temporary route, local DNS and separation from the administration network.

| Measurement | Result of this run |
| --- | --- |
| 1,024-byte UDP | 320 responses to 320 transmissions, with content check |
| Round-trip time per round | Median of 0.035 to 0.043 ms. 95th percentile of 0.085 to 0.198 ms |
| TCP | 327,680 bytes per direction. Aggregate goodput of 76.12 Mbit/s outbound and 224.59 Mbit/s inbound |

The times include the virtual machine's scheduling and the execution of the two stacks. The sample is short and does not allow estimating the throughput or latency of the board, the fiber or the Wi-Fi.

## How to check the kit without USB

In the extracted folder, run

```sh
sha256sum -c SHA256SUMS
sh onu-id offline --recuperacao openwrt/gpon/exemplo-recuperacao.json --json
```

The example uses fictitious data. The [guide](../../bench/BENCH-GUIDE.md) explains the format. The three comparisons with the QEMU reads flagged unconfirmed encryption at both ends of the interval. None of them proves negotiation with an OLT.

## Limits and return

The [29 bench checks](../../planning/ROADMAP.md) are still open. Still missing are measurements of the transceiver and the lane, the burst scheduler, validation of the GMAC and the switch, inventory and registration on the authorized OLT, and real traffic. Keep the fiber disconnected.

There is no change on the board to undo in this test. After a future RAM test, check the installed version, the profile and the LAN on reboot. That return has not yet been proven for this image.
