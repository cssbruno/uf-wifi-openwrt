# UF-WIFI rev. A · Service change and DHCP renewal

**RAM image 74855386 · 22 December 2026**

The driver blocked two attempts to reopen VLAN 600 with IPv4 from the previous session. The protection stayed active after the removal of one of the two addresses. The driver preserved the addresses and accepted a new static configuration after the complete cleanup.

The test was run on the PC in a virtual machine without a disk and without an external interface. The known installed version is still `9c457380`. There was no access to the board, the physical serial, the flash or the OLT.

## Virtual GPON grant change

The test kept the same Linux interface and the same VLAN during the OMCI service change. Both generations allowed VLAN 600. The `stale` column records the protection in `uf-gpon wan`.

| Moment | Generation | Interface | IPv4 in the list | `stale` | Result |
| --- | ---: | --- | ---: | ---: | --- |
| Before the change | 9 | Open | 2 | 0 | Two test addresses configured |
| After the change | 10 | Closed | 2 | 1 | Reopening rejected |
| After the first removal | 10 | Closed | 1 | 1 | Reopening rejected again |
| After the last removal | 10 | Closed | 0 | 0 | Block lifted |
| New static configuration | 10 | Open | 1 | 0 | Opening and new administrative cycle accepted |
| Test cleanup | 10 | Closed | 0 | 0 | Ready for the next DHCP round |

The [driver](../gpon/rtl9607c_onu.c) tracks the VLAN device attached to `pon0`. Removing the last IPv4 or unregistering this device clears the mark. The driver does not store or remove the address values. The block is restricted to the IPv4 of VLAN 600. It does not check IPv6, other VLANs, routing tables or DNS caches.

LuCI shows **Reabertura bloqueada · IPv4 da sessão anterior** (Reopening blocked · IPv4 from the previous session). The [kit guide](../gpon/BANCADA.md#wan-on-vlan-600) explains the `stale` field in `wan=v2`. The PC comparator still accepts `wan=v1`, which does not report whether reopening is blocked.

## DHCP with the GPON session kept

The [timer test](../gpon/vm/guest_lease_timer.h) ran the MIPS `udhcpc` from the image. The VLAN stayed open, with link and GPON grant in generation 9 throughout the sequence. The test server offered 32 seconds per lease. Automatic renewal kept the IPv4 and changed the resolver. The route to the previous DNS was removed before querying the replacement.

The client renewed after **16.134 s** counted from the first ACK. After answering the renewal, the server suspended responses. The times below start from this second ACK and come from the virtual machine's monotonic clock.

| Time | Observed event |
| ---: | --- |
| 16.026 s | First unicast request unanswered |
| 18.041 s | First broadcast request |
| 24.105 s | The client signaled the loss of the lease. The test program removed the DNS route and the IPv4 |
| 32.004 s | Check after the announced lease time. The interface was still without IPv4 and without a route to the gateway or the DNS |

There were 1 unicast request and 3 broadcast requests unanswered. **The deconfiguration occurred before the announced 32 seconds.** The test measures the client notification and the state after the deadline separately. There is no confirmation that the address remains usable for the full lease time.

The same process resumed discovery, received a different address, queried a third resolver and sent an explicit release. The test program confirmed the withdrawal of the last address and of the routes. The network configuration was applied by the VM helper. The image keeps `proto none` and `auto 0` on the WAN.

## Validation and reproduction

- The PC passed 197 tests of the full suite and 175 of the quick one, with cases in common. The 38 MIPS tests passed, including LuCI, and the separate bridge test with the four virtual ports, DHCP and the AP pair.
- The VM confirmed seven DHCP rounds on VLAN 600, in addition to the timer test. It also validated loss of signal, of power confirmation and of isolation. Encryption remained without confirmation in recovery.
- Ten traffic rounds verified the 1,500-byte MTU, 320 UDP responses to 320 transmissions and 327,680 TCP bytes per direction. The results reflect the virtual machine.
- The virtual GMAC recorded 939 publications, 931 confirmations, eight discards and no pending transmission at the end. On reception, it accepted 924 frames and discarded 60 old ones, three without service and 18 by admission criteria.
- The extracted kit checked seven service bindings, 14 WAN samples, six from the OMCI change and six from the timer. The comparator detected the blocked states, a reading from another generation and an altered image. The checks of the three recovery formats also passed.

To repeat the test in the development tree, see the [QEMU prerequisites](../README.md#optional-virtual-kernel-test) and run it from the repository root.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" python3 -B openwrt/gpon/test_vm.py
```

## Checked files

| Artifact | Bytes | SHA-256 |
| --- | ---: | --- |
| RAM image in kit 74855386 (`artifacts/UF-WIFI-RAM-74855386.zip`) | 4,130,375 | `f555d737cae28a02da3fab5edbd984126d16e1ae57c9ed23da8155b58d986eaa` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9,511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| Kit (`artifacts/UF-WIFI-RAM-74855386.zip`) | 4,227,901 | `78fad832859d1787157ce8de48510d3fb8d4e3e975eeb5c671d117a4c58bdb0a` |

Two builds of the image, the device tree and the manifest matched byte for byte. The earlier warning about the unit address of the `/soc` node remains. Two generations of the ZIP file produced the same SHA-256. The ZIP has 49 entries, including the manifest.

The [29 physical checks](../../ROADMAP.md) remain open. The VLAN and DHCP access are assumptions of the test. Transceiver control and calibration, the physical DMA queues and scheduler, OLT registration and real traffic still depend on the bench. Keep the fiber disconnected.
