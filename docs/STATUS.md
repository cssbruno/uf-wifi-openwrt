# Project status

What the [router image](develop/IMAGES.md) does, and how each part was tested.

## Summary

| Part | Tested on the UF-WIFI | Tested only on the PC |
| --- | --- | --- |
| Installation in bank 1 | Yes, over the serial console | Interrupted transfers and power cuts on a simulated flash |
| Start and panel | The first outage after installing [a7db3d12](bench/RESULTS.md#luci-update-to-a7db3d12) remains unexplained. A later restart without fiber on LAN4 restored HTTPS in 41 seconds. | Local build `2e67ca66` includes orderly GPON shutdown and a check before recycling GMAC rings. Hardware validation is pending. |
| Shared GMAC rings | Six consecutive checks passed in [RAM](bench/RESULTS.md#gmac-ring-1-reception-6c38ae90). Three later checks passed on [bank 1](bench/RESULTS.md#bank-1-build-1fbcfd67). | Restart and fault handling, including a late change to bit 16 |
| Laser chip | The [RAM diagnostic](bench/RESULTS.md#rtl8290-profile-validation-26d91a80) applied and rechecked the factory profile twice. [Build cd59dc50](bench/RESULTS.md#bank-1-build-cd59dc50) passed those checks in bank 1. TX remained inhibited. | Fault injection against a register model |
| PON MAC startup | The [RAM test](bench/RESULTS.md#pon-mac-and-retry-validation-c8465488) confirmed a fresh reset on retry and an orderly close. [74565027](bench/RESULTS.md#luci-update-to-74565027) passed the activation checks with fiber. | Faults during configuration readback |
| Registration, OMCI and data over fiber | [Build 5854ce38](bench/RESULTS.md#luci-update-to-5854ce38) stayed in O5 for at least 213 seconds. The chip and RX1 counters advanced, with no accepted OMCI requests, completed replies or WAN address. | Tagged RX1 management requests, OMCI provisioning and data with a simulated provider |
| Internet by DHCP or PPPoE | No | Simulated servers, also difficult ones |
| Forwarding and firewall | No | Virtual kernel and private networks. Speed only in instructions per frame |
| Wi-Fi | The access point was visible, see below | Simulated radio and stations |
| Update from the panel | Nine wired HTTPS updates. The serial console and LuCI confirmed the [latest boot](bench/RESULTS.md#luci-update-to-a7db3d12) after the LAN cable was reconnected. | Virtual board with small images, and a simulated flash with power cuts |
| VPN, names, extra networks, second connection, usage, smart queue | No | Virtual board with other machines on its sockets. The services on the internet are stand-ins on the PC |
| Front lights and their profiles | No | Every order, against a register model |
| Packages and files in flash | No | Virtual board with a flash of 1.8 MB for them |

On this board IO_CMD1 bit 16 reads zero even as ring 1 delivers frames. The [revised driver](driver/RX-RING.md) requires a fresh, valid wired LAN frame after each Ethernet start in this case. Wi-Fi traffic alone cannot confirm ring 1. Compare [RX1 management frames](driver/RX-RING.md#rx1-management-frames) with the [RX activity](features/INTERNET.md#rx-activity) indicators and the DMA counters. Optical power still requires a meter. The [backlog](planning/BACKLOG.md) lists 29 items with what each must show.

## Measured on hardware

These readings come from [earlier versions](bench/RESULTS.md) on the bench, without fiber.

| Component | Observed | Still unknown |
| --- | --- | --- |
| Ethernet | Port `lan3` negotiated 1 Gb/s full duplex. The bridge answered three local pings. | Which socket is which port, throughput |
| 2.4 GHz Wi-Fi | A PC saw the WPA2 access point. The driver accepted an access point and a station at the same time. | Clients, throughput and range |
| Factory profile | Both copies of the laser calibration passed their check. | The optical power that results from it |
| GPON | The serial number and the WAN MAC survived a restart. MAC version `0x11110320`. The MAC reset completed with the burst gate held. | Light level, registration, OMCI and data |
| Laser pins | See [laser control pins](bench/LASER-PINS.md). | Whether GPIO 4 cuts the power |

## What the driver guarantees

The tests check these on every change. A change that weakens one is not accepted.

- **Light is blocked until the provider authorizes the ONU.** The controller checks the supply, the transmit block and the calibration before and after the reset of the lane. A shutdown that the chip does not confirm blocks the next start.
- **Old data never crosses into a new session.** PON frames carry the generation of their service. [Transmit and receive](driver/DATA-PATH.md#native-rx-and-tx) check it under the lock of the ring, and descriptors of an old service return before a new one opens.
- **Only granted VLANs pass.** The [VLAN table](../openwrt/gpon/vlan.patch) is checked before a service opens, during it and after it. The fiber never joins the bridge of the LAN. Only a [television VLAN](features/NETWORKS.md#television) that the owner chose shares a bridge of its own with one socket, and [the driver](../openwrt/gpon/television.patch) accepts no other bridge.
- **A late check stops the service.** If a supervision pass is overdue, the driver refuses data and management at once, even while the cleanup waits.

[Supervising optical startup](driver/LASER.md#supervising-optical-startup) and [management GEM and OMCI](driver/OMCI.md#management-gem-and-omci) explain how.

## Limits

- The installer accepts only the one board of this project, because it compares the boot loader and bank 0 with recorded checksums.
- A power cut during an update from the panel needs the serial console, because two images do not fit in bank 1.
- The driver has no reading of the optical power and no BIP or FEC error count.
- There is no multicast service, so television channels sent that way do not pass.
- The OLT model on the live line is unknown. No specific OLT model has passed a complete service test.
- The board has no source that confirms the encryption state of a service on its own.

## Offline checks

The [local checker](../openwrt/offline.py) checks the built image and compares saved records. It never opens a USB port or a network connection. The examples hold invented data of an older image, so their checks end with code 1 and say so.

```sh
python3 -B openwrt/offline.py
python3 -B openwrt/offline.py --compare openwrt/examples/service.json
python3 -B openwrt/offline.py --omci-profile openwrt/examples/omci-profile.json
python3 -B openwrt/offline.py --omci-sequence openwrt/examples/omci-sequence.json
python3 -B openwrt/offline.py --protection openwrt/examples/protection.json
python3 -B openwrt/offline.py --lan-matrix openwrt/examples/lan.json
python3 -B openwrt/offline.py --measurements openwrt/examples/measurements.json
python3 -B openwrt/offline.py --olt openwrt/examples/olt.json --onu openwrt/examples/onu.status --queues openwrt/examples/queues.json --omci-descriptors openwrt/examples/descriptors.json
python3 -B openwrt/offline.py --traffic openwrt/examples/traffic.json --qemu-series tests/data/recoveries.zip
```

The last one uses the recovery archive of the same [virtual run](develop/VIRTUAL-KERNEL.md) as the traffic file. The [bench guide](bench/README.md) explains each record.
