# Project status

What the router image does, and how each part was tested. The image is the [fiber image for bank 1](../openwrt/README.md#fiber-image-for-bank-1). It is installed in flash and starts at power-on.

## Summary

| Part | Tested on the UF-WIFI | Tested only on the PC |
| --- | --- | --- |
| Installation in bank 1 | Yes, over the serial console | Interrupted transfers and power cuts on a simulated flash |
| Start and panel | Yes, with an earlier version | All pages, on emulated MIPS and on a virtual board |
| Laser chip | The earlier version refused the order with error 67. The correction has not run there yet. | Every order and failure, against a register model |
| Registration, OMCI and data over fiber | No | A simulated provider in a virtual kernel |
| Internet by DHCP or PPPoE | No | Simulated servers, also difficult ones |
| Forwarding and firewall | No | Virtual kernel and private networks. Speed only in instructions per frame |
| Wi-Fi | The access point was visible, see below | Simulated radio and stations |
| Update from the panel | No | Virtual board with small images, and a simulated flash with power cuts |
| Packages and files in flash | No | Virtual board with a flash of 1.8 MB for them |

**The next open step is on the board:** start the corrected version and see whether the laser chip accepts the order. After that comes the registration with the provider. The [backlog](planning/BACKLOG.md) lists 29 items with what each must show.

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
- **Old data never crosses into a new session.** PON frames carry the generation of their service. [Transmit and receive](../openwrt/gpon/README.md#native-rx-and-tx) check it under the lock of the ring, and descriptors of an old service return before a new one opens.
- **Only granted VLANs pass.** The [VLAN table](../openwrt/gpon/vlan.patch) is checked before a service opens, during it and after it. The fiber never joins the bridge of the LAN.
- **A late check stops the service.** If a supervision pass is overdue, the driver refuses data and management at once, even while the cleanup waits.

[Supervising optical startup](../openwrt/gpon/README.md#supervising-optical-startup) and [management GEM and OMCI](../openwrt/gpon/README.md#management-gem-and-omci) explain how.

## Limits

- The installer accepts only the one board of this project, because it compares the boot loader and bank 0 with recorded checksums.
- A power cut during an update from the panel needs the serial console, because two images do not fit in bank 1.
- The driver has no reading of the optical power and no BIP or FEC error count.
- No brand of OLT has been tested. The driver follows the standard and has no list of brands.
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

The last one uses the recovery archive of the same [virtual run](../openwrt/README.md#optional-virtual-kernel-test) as the traffic file. The [bench guide](bench/BENCH-GUIDE.md) explains each record.
