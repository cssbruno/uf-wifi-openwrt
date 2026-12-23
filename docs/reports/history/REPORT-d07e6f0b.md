# UF-WIFI rev. A · Check after reset and loss of supervision

**RAM image d07e6f0b · 22 December 2026**

The [GPON controller](../../../openwrt/gpon/rtl9607c_rxtx.c) now repeats the transceiver and switch checks after the lane reset. From O2 onwards, if the monitor does not complete the check within the deadline, the driver blocks new management requests and data traffic.

The work took place on the PC. The virtual machine used an x86-64 kernel, the test module with the driver code, synthetic devices and MIPS tools extracted from the image. The VM had no disk or external interface. There was no access to the board, the physical serial port, the flash or an OLT.

## Checks before O2

The profile is applied only once. The controller rereads A0, A2, A4 and APC in forward and reverse order during application, before lane preparation and after the reset. That is 24 block reads and 24 SMBus status samples per successful startup. The check ends with TX blocked and before enabling the interrupt.

After the reset, the [VLAN control](../../../openwrt/gpon/rtl9607c_tables.c) repeats the five port checks and reads the 4,096 entries again, including the reserved ones. Every 32 entries and at the end, the controller checks the TX block, the power and the startup deadline. It preserves the table when it finds a mismatch.

| Failure introduced after the virtual reset | Cases |
| --- | ---: |
| Change of one byte in each of the four optical blocks | 4 |
| Bus failure in each SMBus status sample | 8 |
| Loss of isolation in the switch mask | 1 |
| Deadline expiry or loss of the block in the last sample | 2 |
| Global filtering, ingress, PVID and tag retention on both ports | 5 |
| PON port in entry 4095, read error or expiry after 2,048 entries | 3 |
| Change of interrupt polarity | 1 |

The [startup test](../../../openwrt/gpon/vm/fixture.c) requires each attempt to be stopped without opening a session, without taking the IRQ, without rewriting the table and without keeping power or a partial profile. When testing the halfway point of the table, the first simulation changed the deadline after the routine had already read it. The test detected the difference of 32 entries. The injection now happens before the deadline is read.

## Deadline during the session

The physical integration must provide the startup and supervision deadlines separately. The five-minute margin used in the VM accommodates the emulation. The tests force the expiry and do not require a five-minute wait. The choice of values for the board depends on bench measurements.

The controller only renews the deadline after confirming frame progress, processing GTC events and checking the active paths. The arrival of packets or isolated interrupts does not renew the session. The clock includes the system's suspend time. LuCI and `uf-gpon guard` identify this failure as `watchdog`, separately from startup and from the activation TO1 deadline.

The cleanup routine needs access to the kernel's network lock, called RTNL. The O5 test keeps this lock held and forces the expiry with an OMCI response and a data transmission in progress. It requires rejection of a new send and of a new OMCI request before releasing the lock. Descriptors already handed to DMA still depend on confirmation of their return. The software cannot stop a physical operation in progress or replace the transmitter's electrical protection.

## Results in QEMU

The test rejected the 24 faulty startups. In O2, it confirmed the renewal after a full check and stopped the session when the deadline expired before or during the check. In O5, the test kept connections open during four independent failures.

| Virtual event | Session before → after | Generation before → after | Result |
| --- | --- | --- | --- |
| Loss of signal | 63 → 64 | 11 → 12 | New virtual registration and OMCI provisioning |
| Loss of power confirmation | 64 → 65 | 24 → 25 | Service withdrawn even without a GTC alarm |
| Inclusion of the PON in a reserved VLAN | 65 → 66 | 25 → 26 | Suspension of service and recovery after isolation is restored |
| Supervision deadline expired | 66 → 67 | 26 → 27 | Rejection of data and OMCI before the cleanup routine |

The generations between 12 and 24 correspond to the intermediate tests of inconsistent offers and DMA failures. At each interruption, the controller withdrew the service with one data descriptor pending. The descriptor was counted among the discards before resumption. The accepted RX counter stayed stable during the pause. Each test sent a frame with the grant absent and confirmed the discard.

At the last interruption, LuCI and the `uf-gpon guard` command use the cause `watchdog`. The VM recorded `guard=idle last=watchdog phase=5 trips=106`. The new session preserved the number 106. The total of published descriptors stayed at 940 during the pause, with 931 completed, 8 discarded and 1 pending. After the return, there were 9 discarded and none pending. The accepted reception counter stayed at 919 in both samples.

The MIPS client obtained eight DHCP leases on VLAN 600. The test verified DNS and loss of the route in the four interruptions. In all of them there was a residual IPv4 with reopening blocked. The new generation started without IPv4 and with the interface closed. The client obtained an address again after the reopening. The separate automatic renewal test confirmed the renewal at 16.150 s and, after responses were suspended, the removal of the address at 24.113 s of the second lease.

The 11 traffic rounds returned 352 of 352 identified datagrams. The 95th percentile of the round-trip time ranged from 0.101 to 1.055 ms per round. TCP transferred 32,768 bytes per direction in each round. The aggregate rates were 26.69 Mbit/s for sending and 75.45 Mbit/s for receiving. These times and rates describe the VM and the PC's scheduling. The fiber speed remains unknown.

## Local check

The records file (`artifacts/QEMU-d07e6f0b.zip`) contains only the four synthetic tests in JSON v4. The OLT profile comes from the test scenario. The counters and WAN reads come from the run. Extract the JSON files into the folder of the already unpacked RAM kit (`artifacts/UF-WIFI-RAM-d07e6f0b.zip`), next to the `onu-id` program. Check, for example, the supervision case.

```sh
sh onu-id offline --recuperacao qemu-d07e6f0b-watchdog.json --json
```

The expected result in each case is **exit code 1**, with ONU encryption unconfirmed in both the earlier and the later reads. The checker does not assume the negotiation. The kit's fictitious example `openwrt/gpon/exemplo-recuperacao-wan.json` uses two agreeing sides and returns zero.

To repeat the tests in the development tree, check the [dependencies](../../../openwrt/README.md#optional-virtual-kernel-test) and use a new path for the ZIP.

```sh
bash openwrt/build.sh --recheck
bash scripts/test.sh --full
bash scripts/test.sh
export UF_QEMU_MIPS="$(command -v qemu-mips-static)"
bash scripts/test.sh --mips
bash scripts/test.sh --bridge
python3 -B openwrt/gpon/test_vm.py --recoveries qemu.zip
```

200 tests passed in the full suite and 178 in the fast one, with cases in common. The 38 MIPS tests and the isolated test of the bridge with four virtual ports and one Ethernet pair in place of the radio also passed. The image, the device tree and the manifest matched byte for byte across two builds. The earlier warning on the `/soc` node remains. The kit ZIP had the same SHA-256 in two generations and contains 50 entries, including the manifest.

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| UF-WIFI-RAM.uImage in kit d07e6f0b (`artifacts/UF-WIFI-RAM-d07e6f0b.zip`) | 4,130,727 | `eb3e09c7658990fe6f67ec0897d4884b7f3fa0b0a3d688ed8c0b8315b0f3563e` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9,511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-d07e6f0b.zip` | 4,230,608 | `956fa1bfa6ab52afe9327cd7158caae02c2e0d7f6cbbf6dabd6c56faa51a1aa4` |
| `artifacts/QEMU-d07e6f0b.zip` | 10,895 | `0891fe2043c61de1ff188788ee0e8eba41b6a2038ee5fee05fa0f0c606476d22` |

The [29 bench checks](../../planning/ROADMAP.md) remain open. The known installed version is `9c457380`. Still missing are the electrical control and calibration of the real transceiver, lane timing, integration of the physical GMAC queues and interrupts, registration on the OLT and confirmation of service and traffic on the board. Keep the fiber disconnected.
