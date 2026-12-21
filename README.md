# OpenWrt in RAM for the Ubiquiti UF-WIFI

This experimental port targets the **UFiber WiFi rev. 1.0 with a Realtek RTL9607C rev. A**. One RAM image combines Linux 6.18.68, OpenWrt 25.12.6 userspace, a four-port Ethernet bridge, MediaTek MT7603 Wi-Fi, a read-only GPON monitor and a native ONU identity driver.

> **Bench use only. Keep the fiber disconnected from the UF-WIFI.** The image does not register an ONU or carry GPON traffic. The verified bench device starts from bank 0 with a single bootable image. Do not use this initramfs with sysupgrade, web updates or TFTP recovery.

[Build and run](openwrt/README.md) · [Bench results](openwrt/BENCH.md) · [GPON driver](openwrt/gpon/README.md) · [Device tree](openwrt/uf-wifi.dts)

## LuCI on the device

Connect a single computer directly to the LAN using DHCP. Open [LuCI](https://192.168.58.1/) with the local account in `private/UF-WIFI-LuCI.txt`. The [bench guide](openwrt/gpon/BANCADA.md) covers session edits, USB persistence and the temporary SLID field. The test network serves DHCP without a default route or DNS. Keep it isolated from existing DHCP servers.

## Current status

The [current RAM image](openwrt/BENCH.md#current-build) (`478ba677`) passed a byte-for-byte rebuild. The installed image remains `9c457380`. The RAM build checks the switch's DSA conduit and keeps learned VLANs inactive across service changes. It includes the [native RX/TX handler](openwrt/gpon/README.md#native-rx-and-tx) and the [switch interrupt binding](openwrt/gpon/README.md#switch-interrupt-on-the-uf-wifi). The [virtual kernel test](openwrt/README.md#optional-virtual-kernel-test) exercises the GPON interrupt gate, automatic serial response, ONU-ID updates, OMCI and bidirectional UDP and TCP. The guest supplies the register bus, [management queues](openwrt/gpon/README.md#management-gem-and-omci) and line controls.

The [latest UF-WIFI bench test](openwrt/BENCH.md#dsa-and-vlan-handoff) booted `478ba677` from RAM. It verified the saved profile, CPU port and tagger, local RX/TX frame handling, LuCI VLAN edits and LAN3 connectivity. The GPON lane remained off. The table includes earlier Wi-Fi measurements.

| Component | Observed on hardware | Still unverified |
| --- | --- | --- |
| Boot | U-Boot verified the RAM transfer over YMODEM. Linux booted with the expected device tree. | Other board revisions |
| Ethernet | Logical port `lan3` negotiated 1 Gb/s full duplex. The bridge answered three local IPv6 pings. | Socket numbering, throughput and internet access |
| 2.4 GHz Wi-Fi | The PC detected a WPA2 access point. In a separate test, the driver accepted simultaneous AP and station interfaces while both were down. | Client association, DHCP and traffic through a repeater |
| GPON | The native driver restored the saved serial and Linux `pon0` MAC after an automatic boot. The hardware reported lane 0 mode `0x1f` (off), MAC version `0x11110320`, `RST_DONE=0` and `SOFT_RST=0`. | Physical lane and MAC initialization, optical activation, OMCI and GEM forwarding |
| Clock and transmitter | The 125 MHz override and burst override were selected. The burst value was 0. TX disable delay code was 4. | GPON clock lock, pin polarity and physical transmitter inhibition |

## Local diagnostics

Under **Rede / GPON → VLANs da WAN**, add up to eight extra IDs. Automatic mode also creates separate VLAN interfaces for up to eight tags received from a live data service. The fixed VLAN 600 returns at boot. Extra manual IDs last until reboot.

The [passive VLAN detector](openwrt/gpon/README.md#gpon-wan-vlan-and-passive-detection) reports received service tags separately from the configured WAN VLAN 600. The [registration request handler](openwrt/gpon/README.md#registration-request-handling) has a simulated credential source and scheduler only in the test guest. The real board remains offline.

The [OLT selector](openwrt/gpon/README.md#olt-mode) starts in **Auto**. The [common profile](openwrt/gpon/README.md#common-baseline-profile) responds to baseline OMCI queries, snapshots and reset. Use **Somente bancada** to block GPON session entry while retaining offline tests. Use the [USB save command](openwrt/gpon/BANCADA.md) to persist the mode on this bench device. No OLT brand has been verified on fiber.

For [RX/TX loopback](openwrt/gpon/README.md#test-rx-and-tx), run `python3 -B openwrt/gpon/native_id.py rx-tx` on the PC with the matching RAM image running and fiber disconnected. This checks three frames inside the driver. It does not measure optical power or test delivery through an OLT.

After a verified RAM boot, run `uf-check` for Ethernet carrier, speed, duplex, packet and error counts, memory and Wi-Fi status. With the fiber disconnected and the radio off, run `uf-gpon diagnose` for the controller revision, port 5 flags and MAC reset state. For structured data, use `uf-gpon snapshot`. The [GPON guide](openwrt/gpon/README.md) explains what each reading can establish.

Use [`uf-gpon activation-check`](openwrt/gpon/README.md#check-the-controller-and-test-the-serial) to check the profile, lane, reset, clock and burst settings without changing the controller. The separate `uf-gpon identity test` simulates serial assignment and ranging in RAM. A simulated O5 leaves the real link down.

The [clock and transmitter checks](openwrt/gpon/README.md#clock-and-transmitter-checks) expose pin routing, GPIO data, clock configuration, burst override, TX disable timing and loss-input settings. The host checks for clock and pin changes during the transmitter read. These observations cannot verify optical power or clock lock.

Run `uf-gpon test-reset` to exercise the [initialization code](openwrt/gpon/reset_writer.c) against a register model in RAM. It checks lane selection, the poll, independent clock conditions, 125 MHz override release, MAC reset and the downstream decoder. Hardware initialization still needs a verified clock, transmitter inhibition and board-specific lane preparation. See the [test plan](openwrt/gpon/README.md#testing-the-reset-writer).

## Local identity

Run **`uf-gpon identity set`** on the OpenWrt RAM console to enter the technician-assigned GPON serial and `pon0` MAC. The [native driver](openwrt/gpon/README.md#native-onu-identity) stages console edits in RAM and can test the serial against synthetic messages. On this board, use `python3 -B openwrt/gpon/native_id.py salvar` on the PC to save the active profile and verify it after restart. It leaves the link down. Only the separate [stock editor](openwrt/gpon/README.md#stock-firmware-identity-editor) needs firmware 4.0.4.

Use `uf-id set serial` and `uf-id set label` at the board console to tag a test unit. Run `uf-id status` to see which fields are set without displaying their values. These inventory fields have no effect on the factory serial or GPON registration.

The [local profile](openwrt/README.md#local-identity) also controls the Linux bridge MAC, the access point MAC and its network name. All changes disappear on reboot.

## Wi-Fi options

The radio starts disabled. Stop the bench DHCP and HTTPS services with `/etc/init.d/uf-luci stop` before bridging to any other network. Disconnect that network before restarting the unit. The same [console controller](openwrt/wifi/uf-ap) supports two ways to connect the access point to an upstream router.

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
| [rtl9607c_controller.c](openwrt/gpon/rtl9607c_controller.c) | Bind the switch register map, consume downstream messages, queue O5 replies and track provisioning changes |
| [rtl9607c_onu.c](openwrt/gpon/rtl9607c_onu.c) | Manage the GPON serial and Linux `pon0` MAC and handle Ethernet RX/TX for a provisioned service |
| [rtl9607c_channel.h](openwrt/gpon/rtl9607c_channel.h) | Inspect GTC status, decode downstream messages and validate replies against a controller's grant window |
| [rtl9607c_data.h](openwrt/gpon/rtl9607c_data.h) | Encode and decode switch tags and define the controller interface |
| [onu_activation.c](openwrt/gpon/onu_activation.c) | Process synthetic activation messages, grants, signal loss and timeouts |
| [guarded.py](openwrt/gpon/guarded.py) | Verify the image, boot it in RAM or query an existing session |

## Contributing

Include the board revision, image hash, expected behavior and observed result. Keep raw logs, private keys, passwords, MAC addresses, serial numbers, calibration data and flash dumps out of issues and commits. The directories `private/` and `work/` are ignored by Git.

This is an independent project. Files with SPDX identifiers retain their stated licenses. The kernel monitor uses GPL-2.0-only. See the [MediaTek firmware notice](openwrt/wifi/LICENSE.mt7603) for the radio firmware used during the build.
