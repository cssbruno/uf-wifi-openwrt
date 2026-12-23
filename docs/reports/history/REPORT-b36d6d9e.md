# UF-WIFI rev. A · Offline WAN test on image b36d6d9e

**22 December 2026** · The MIPS DHCP client received seven distinct addresses on virtual VLAN 600. In three failures, traffic stopped and the routes to the peer and to DNS became unavailable. Linux still kept an IPv4 on the disabled interface. The test detected this address, removed only the IPv4 leased in that round and confirmed the cleanup before the next lease.

The RAM image keeps the WAN disabled at boot. The test used DHCP as a lab assumption. The carrier's VLAN and access method still need to be confirmed.

## What was exercised

QEMU ran the driver's common code on a Linux x86-64 kernel, without a disk and without an external network card. The `udhcpc` client came from the MIPS BusyBox of the verified image. A test server in another network namespace of the virtual machine supplied the address, the mask, the gateway, the DNS and a lease time of 120 seconds. The server checked the transaction identifier, the client MAC and the selection of address and server.

The [test program](../../../openwrt/gpon/vm/guest_dhcp.h) checked the parameters handed to the client script. The [IP test](../../../openwrt/gpon/vm/ip.c) applied the address and a specific route to DNS, without changing the default route. The query used a socket not bound to an interface or source address. The peer checked the origin, the query content and the isolation of the administration network.

| Round | Service generation | Event and result |
| ---: | ---: | --- |
| 1 | 9 | First lease and bidirectional traffic |
| 2 | 10 | New lease after OMCI reconfiguration |
| 3 | 11 | Loss of signal with open connections and DNS route installed |
| 4 | 12 | New simulated O5 and resumption with another address |
| 5 | 24 | Loss of transceiver power confirmation |
| 6 | 25 | Resumption and loss of isolation in the virtual switch |
| 7 | 26 | New service with VLAN 600 and traffic restored |

In each failure, the controller closed the VLAN. Before removing the address, the test opened new sockets and verified that the gateway and the DNS had become unreachable. Both directions of UDP stopped. The address cleanup was done by the VM test program. The image's driver does not remove addresses belonging to others. The test used new leases after recovery. Timer-driven renewal and expiry of the DHCP lease remain unvalidated.

## How to check a capture

The `uf-gpon wan` command reports the local index, the grant generation, the VLAN authorization, the interface opening, the link and the IPv4 count. It does not show addresses or subscriber identifiers. LuCI indicates **IPv4 mantido com a VLAN inativa** (IPv4 kept with the VLAN inactive) when it detects the residual state. The presence of an IPv4 alone does not prove access.

To check the local example, enter the folder extracted from the RAM kit (`artifacts/UF-WIFI-RAM-b36d6d9e.zip`) and run the command below.

```sh
sh onu-id offline --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --wan openwrt/gpon/exemplo-wan.txt --json
```

The [bench guide](../../bench/BENCH-GUIDE.md#wan-on-vlan-600) explains the readings and the exit codes. The test with the extracted copy checked seven service captures and 14 WAN readings, including the three residual addresses. Swapping files between generations produced a mismatch. Extra fields and a corrupted copy of the image were rejected. The three recovery sequences kept encryption unconfirmed. The v1, v2 and v3 comparisons were verified.

## Checks

| Test | Result |
| --- | --- |
| PC | 195 tests in the full suite and 173 in the quick one, with overlap |
| C code | Core, activation, channel and storage tests with AddressSanitizer and UndefinedBehaviorSanitizer. The IP program compiled with GCC and Clang with warnings treated as errors |
| MIPS and LAN | 38 tests, including LuCI. Separate bridge test with DHCP, four virtual links, AP pair and PON isolation |
| Local traffic | Ten rounds across `pon0`, `pon0.303` and `pon0.600`. 1,500-byte IPv4 MTU, local DNS and 320 responses to 320 UDP transmissions of 1,024 bytes. TCP of 327,680 bytes in each direction |
| Data DMA | 918 publications, 910 valid completions, eight discards and nothing pending at the end |
| Reception | 894 frames accepted, 60 old, three without service and 18 rejected |
| Simulated activation | Five automatic entries into O5, nine expired TO1 deadlines, three events handled by the monitor and five interrupt failures |

In the last run, the round-trip medians per round ranged from 0.047 to 0.060 ms, and the 95th percentile was between 0.093 and 0.151 ms. The TCP data rate was 31.73 Mbit/s outbound and 169.50 Mbit/s inbound. These measurements reflect the virtual environment and the PC load.

## Local files

| Artifact | Bytes | SHA-256 |
| --- | ---: | --- |
| RAM image in the version kit (`artifacts/UF-WIFI-RAM-b36d6d9e.zip`) | 4,130,263 | `c9a181009c1d207845bec621099d6105f342ef0e8474f16a24c98875773558eb` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9,511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| Kit (`artifacts/UF-WIFI-RAM-b36d6d9e.zip`) | 4,227,151 | `d531e118d2f31c5896ba33a92fb2bd007d7242202f9545f97890acb693a93387` |

Two builds produced the same image, device tree and hash list. The existing warning about the missing unit address on the `/soc` node remains. Two generations of the kit produced the same ZIP. The file contains 49 entries, including the integrity manifest.

## Limits

The known installed version is still `9c457380`. There was no access to the board, the physical serial, the flash or the OLT. The [29 physical checks](../../planning/ROADMAP.md) remain open. Stages 25 to 27 gained virtual coverage. Transceiver control and calibration, integration of the scheduler and the physical DMA queues, registration and service on the OLT still depend on the bench. Keep the fiber disconnected.
