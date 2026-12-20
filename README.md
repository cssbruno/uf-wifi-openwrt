# OpenWrt in RAM for the Ubiquiti UF-WIFI

This experimental port runs on the **UFiber WiFi rev. 1.0 with a Realtek RTL9607C rev. A**. One RAM image combines Linux 6.18.68, OpenWrt 25.12.6 userspace, a four-port Ethernet bridge, MediaTek MT7603 Wi-Fi and a read-only GPON monitor.

> **Bench use only. Keep the fiber disconnected from the UF-WIFI.** The image does not register an ONU or carry GPON traffic. Do not write it to flash or use it with sysupgrade, web updates or TFTP recovery.

[Build and run](openwrt/README.md) · [Bench results](openwrt/BENCH.md) · [GPON driver](openwrt/gpon/README.md) · [Device tree](openwrt/uf-wifi.dts)

## Current status

The RAM image passed offline tests and a byte-for-byte rebuild. Its device tree matches the one tested on the board. **The new image still needs a hardware boot test.** The observations below come from earlier sessions on the same unit.

| Component | Observed on hardware | Still unverified |
| --- | --- | --- |
| Boot | U-Boot accepted a RAM transfer over YMODEM. Linux detected 256 MiB of RAM. | Booting the current image |
| Ethernet | Logical port `lan3` negotiated 1 Gb/s full duplex. The bridge answered three local IPv6 pings. | Socket numbering, throughput and internet access |
| 2.4 GHz Wi-Fi | The PC detected a WPA2 access point. In a separate test, the driver accepted simultaneous AP and station interfaces while both were down. | Client association, DHCP and traffic through a repeater |
| GPON | Nine readings returned MAC version `0x11110320` with `RST_DONE=0` and `SOFT_RST=0`. The local ubus service agreed with the driver. | MAC initialization, optical activation, OMCI and GEM forwarding |

## Local diagnostics

After a verified RAM boot, run `uf-check` for Ethernet carrier, speed, duplex, packet and error counts, memory and Wi-Fi status. With the fiber disconnected and the radio off, run `uf-gpon diagnose` for the controller revision, port 5 flags and MAC reset state. For structured data, use `uf-gpon snapshot`. The [GPON guide](openwrt/gpon/README.md) explains what each reading can establish.

Run `uf-gpon test-reset` to exercise the [MAC reset writer](openwrt/gpon/reset_writer.c) against a register model in RAM. It checks assertion, release, completion and the downstream decoder. The boot image exposes no hardware reset command. See the [test plan](openwrt/gpon/README.md#testing-the-reset-writer) for the remaining hardware work.

## Local identity

Use `uf-id set serial` and `uf-id set label` at the board console to tag a test unit. Run `uf-id status` to see which fields are set without displaying their values. These inventory fields have no effect on the factory serial or GPON registration.

The [local profile](openwrt/README.md#local-identity) also controls the Linux bridge MAC, the access point MAC and its network name. All changes disappear on reboot.

## Wi-Fi options

The radio starts disabled. The same [console controller](openwrt/wifi/uf-ap) supports two ways to connect the access point to an upstream router.

- **Ethernet** — `uf-ap on` starts the AP on channel 1. The default name is `UFiber-AP`. Use one LAN uplink to a router that provides DHCP.
- **Experimental wireless repeater** — `uf-ap repeat` adds a four-address station to the same bridge. It requires a compatible 2.4 GHz WDS access point. Keep all Ethernet ports disconnected in this mode.

Use `uf-ap status` to inspect the link and `uf-ap off` to restore the disabled profile. Read the [bench setup and test procedure](openwrt/README.md#5-test-wi-fi-separately) before enabling the radio. Client forwarding over WDS remains unverified.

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
| [uf-id](openwrt/uf-id) | Edit inventory fields and local network settings for one boot |
| [uf-ap](openwrt/wifi/uf-ap) | Radio checks, access point and WDS controls |
| [rtl9607c_gpon.c](openwrt/gpon/rtl9607c_gpon.c) | Add read-only GPON and switch diagnostics to the Linux DSA driver |
| [guarded.py](openwrt/gpon/guarded.py) | Verify the image, boot it in RAM or query an existing session |

## Contributing

Include the board revision, image hash, expected behavior and observed result. Keep raw logs, private keys, passwords, MAC addresses, serial numbers, calibration data and flash dumps out of issues and commits. The directories `private/` and `work/` are ignored by Git.

This is an independent project. Files with SPDX identifiers retain their stated licenses. The kernel monitor uses GPL-2.0-only. See the [MediaTek firmware notice](openwrt/wifi/LICENSE.mt7603) for the radio firmware used during the build.
