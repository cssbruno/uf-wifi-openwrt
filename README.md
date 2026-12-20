# OpenWrt in RAM for the Ubiquiti UF-WIFI

This experimental port runs on the **UFiber WiFi rev. 1.0 with a Realtek RTL9607C rev. A**. One RAM image combines Linux 6.18.68, OpenWrt 25.12.6 userspace, a four-port Ethernet bridge, MediaTek MT7603 Wi-Fi and a read-only GPON monitor.

> **Bench use only. Keep the fiber disconnected from the UF-WIFI.** The image does not register an ONU or carry GPON traffic. Do not write it to flash or use it with sysupgrade, web updates or TFTP recovery.

[Build and run](openwrt/README.md) · [Bench results](openwrt/BENCH.md) · [GPON driver](openwrt/gpon/README.md) · [Device tree](openwrt/uf-wifi.dts)

## Current status

The unified English build passed offline tests and a byte-for-byte rebuild. Its device tree matches the one tested on the board. **The new image still needs a hardware boot test.** The observations below come from earlier sessions on the same unit.

| Component | Observed on hardware | Still unverified |
| --- | --- | --- |
| Boot | U-Boot accepted a RAM transfer over YMODEM. Linux detected 256 MiB of RAM. | Booting the unified build |
| Ethernet | Logical port `lan3` negotiated 1 Gb/s full duplex. The bridge answered three local IPv6 pings. | Socket numbering, throughput and internet access |
| 2.4 GHz Wi-Fi | The PC detected a WPA2 access point. In a separate test, the driver accepted simultaneous AP and station interfaces while both were down. | Client association, DHCP and traffic through a repeater |
| GPON | Nine readings returned MAC version `0x11110320` with `RST_DONE=0` and `SOFT_RST=0`. The local ubus service agreed with the driver. | MAC initialization, optical activation, OMCI and GEM forwarding |

## Try it without a board

On Linux, run the source tests from the repository root with Bash, Python 3.10+, GCC and `hexdump`. These tests use synthetic data and pseudoterminals. They require no downloads, credentials or hardware.

```sh
bash scripts/test.sh
```

To build the image, check the [host dependencies and radio database](openwrt/README.md) first. Run these commands from the repository root.

```sh
bash openwrt/build.sh --download
bash scripts/test.sh --full
```

The build produces `openwrt/UF-WIFI-RAM.uImage` and its device tree. The repository contains [reference hashes](openwrt/SHA256SUMS). Generated binaries stay local.

## Project layout

| Path | Purpose |
| --- | --- |
| [build.sh](openwrt/build.sh) | Prepare pinned upstream sources and build the single RAM target |
| [ramfs.py](openwrt/ramfs.py) | Assemble the temporary filesystem and network configuration |
| [uf-ap](openwrt/wifi/uf-ap) | Radio checks and access point controls |
| [rtl9607c_gpon.c](openwrt/gpon/rtl9607c_gpon.c) | Add read-only GPON and switch diagnostics to the Linux DSA driver |
| [guarded.py](openwrt/gpon/guarded.py) | Verify the image, boot it in RAM or query an existing session |

## Contributing

Include the board revision, image hash, expected behavior and observed result. Keep raw logs, private keys, passwords, MAC addresses, serial numbers, calibration data and flash dumps out of issues and commits. The directories `private/` and `work/` are ignored by Git.

This is an independent project. Files with SPDX identifiers retain their stated licenses. The kernel monitor uses GPL-2.0-only. See the [MediaTek firmware notice](openwrt/wifi/LICENSE.mt7603) for the radio firmware used during the build.
