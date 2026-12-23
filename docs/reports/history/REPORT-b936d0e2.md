# UF-WIFI rev. A · Opening of the GPON management channel

**RAM image b936d0e2 · 22 December 2026**

An ONU can reach O5 and still be unable to exchange management messages. This version checks whether the resources reserved for the OMCI channel remain available while the controller prepares the `Configure_Port-ID` acknowledgment.

## What the driver checks

The [controller](../../../openwrt/gpon/rtl9607c_controller.c) performs two checks with management reception blocked. The first happens after preparing the sixth word of the response and before placing it in the urgent queue. The second happens after enqueuing and before unblocking reception.

| Moment of the failure | Required behavior |
| --- | --- |
| Before enqueuing | No acknowledgment enters the queue. The channel remains closed. |
| After enqueuing | An acknowledgment has already entered the queue. The controller stops the session without enabling the channel or repeating the message. |
| During response preparation | If supervision expires, writing stops before the next word. |
| During operation | If the transmit reservation changes, the monitor withdraws the session and requires a new activation. |

Enqueuing an acknowledgment in the MAC does not prove that the OLT received it. The software cannot withdraw an acknowledgment already handed to the queue. The board owner must ensure that the DMA engine does not consume the new ring before opening and that the stop is confirmed before freeing the buffers.

## Failures introduced in QEMU

The [test](../../../openwrt/gpon/vm/guest_activation.h) uses a new session for each failure. The descriptor tests modify the last slot of the ring and keep the first one intact. Therefore, checking only the head of the queue would be insufficient.

| Resource | Individual changes | Per moment |
| --- | --- | ---: |
| Receive ring | Buffer address, premature completion, end of ring, size and two metadata words | 6 |
| Configuration and interrupt | Published base address, interrupt read error and pending event | 3 |
| Transmit reservation | SID, GEM, session, last response identifier and extended format support | 5 |
| Management route | Receive decoder and transmit GEM | 2 |
| Isolation and supervision | PON port ingress filtering and expired deadline | 2 |

The 18 cases are repeated on both sides of the enqueuing. Two additional tests expire the deadline after the third word of the acknowledgment and change the GEM reserved for transmission after opening. The controller must preserve the first cause of failure, close the path in the switch, shut down reception and free the resources after the confirmed stop. None of these tests should count an OMCI message as received or transmitted.

## Channel opening result

The 38 tests passed. In the 18 failures before enqueuing, the virtual MAC received no acknowledgment. In the 18 later failures, it received one per attempt. Reception stayed closed in the 36 cases. The deadline test stopped the response after the third word. In the last case, the channel opened correctly and the monitor detected the later change of the TX reservation GEM. The session was withdrawn.

The `uf-gpon gtc` counter recorded 44 automatic entries into O5, including the 38 attempts dedicated to management channel failures. The service check also needs to verify whether the management channel is operational, whether there was OMCI provisioning and whether there is an active data grant.

## Recovery and network

The full test kept the channel operational in the valid scenarios, including OMCI provisioning, loss of signal and reactivation. Each failure below left one data descriptor pending. The controller discarded that descriptor before resuming traffic and rejected a test frame during the interruption. The driver blocked the reopening of VLAN 600 while a previous IPv4 address remained.

| Virtual failure | Previous → new session | Previous → new generation |
| --- | --- | --- |
| Loss of signal | 101 → 102 | 11 → 12 |
| Loss of power confirmation | 102 → 103 | 24 → 25 |
| Loss of VLAN isolation | 103 → 104 | 25 → 26 |
| Supervision deadline expired | 104 → 105 | 26 → 27 |

The difference between generations 12 and 24 comes from the intermediate tests of rejected offers and DMA failures. The test ended with 1,025 data descriptors published, 1,016 completed, 9 discarded and none pending. The management channel counted 52 receptions and 39 transmissions. The monitor recovered two receptions without interrupt delivery.

The MIPS client obtained eight DHCP leases. The 11 rounds of virtual traffic returned 352 of 352 UDP datagrams. Each round transferred 32,768 TCP bytes per direction. The results describe the virtual environment. Fiber throughput remains unknown.

## Local validation

The MIPS build and the rebuild produced identical image, device tree and manifest. The earlier warning about the unit address of the `/soc` node remains. The kit ZIP came out identical in two generations and contains 50 entries, including the manifest. The full suite passed 200 tests and the fast one 178, with cases in common. The 38 MIPS tests and the DHCP test on an isolated bridge with four virtual ports and one Ethernet pair simulating the access point link also passed.

The controller tests use the driver module in an x86-64 kernel, with virtual GMAC, bus, interrupts and transceiver. The MIPS tools come from the RAM image. QEMU has no disk or external network adapter. There was no access to the board, the physical serial port, the flash or an OLT.

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` in this version's kit | 4,131,287 | `bc730839ab70af289a99d4c8162aed860c8e401bfbbbea8e7a654134840e11ef` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9,511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-b936d0e2.zip` | 4,231,526 | `54f660a7d350d1788350ab80452af9c53c5c54d71ae24d24e7c4c38e0b579317` |
| `artifacts/QEMU-b936d0e2.zip` | 10,915 | `6eb50a66cb31c39a1d413f1bd277ec445db2fbd6b851de9abb5ecf62dea5c346` |

Extract the four QEMU JSON records into the folder of the unpacked kit, next to `onu-id`. Check one case with the command below.

```sh
sh onu-id offline --recuperacao qemu-b936d0e2-watchdog.json --json
```

The checker returns exit code 1 in the four cases. The two expected open items in each record are the ONU encryption before and after recovery. The virtual OLT provides the expected profile, but the scheduler does not confirm the negotiation independently. The files describe the four service recoveries. The channel opening failure tests are run by the [test module](../../../openwrt/gpon/vm/guest_activation.h).

To repeat the tests in the development tree, follow the [virtual test dependencies](../../../openwrt/README.md#optional-virtual-kernel-test) and choose a new file name for the export.

```sh
bash openwrt/build.sh --recheck
bash scripts/test.sh --full
bash scripts/test.sh
export UF_QEMU_MIPS="$(command -v qemu-mips-static)"
bash scripts/test.sh --mips
bash scripts/test.sh --bridge
python3 -B openwrt/gpon/test_vm.py --recoveries qemu.zip
```

The [29 physical checks](../../planning/ROADMAP.md) remain open. The known installed version is still `9c457380`. Still to do are the electrical control and calibration of the transceiver, lane timing, the real GMAC queues and interrupts and the validation of registration and traffic on a bench OLT. Keep the fiber disconnected.
