# OpenWrt in RAM for the Ubiquiti UF-WIFI

This experimental port targets the **UFiber WiFi rev. 1.0 with a Realtek RTL9607C rev. A**. One RAM image combines Linux 6.18.68, OpenWrt 25.12.6 userspace, a four-port Ethernet bridge, MediaTek MT7603 Wi-Fi, a read-only GPON monitor and a native ONU identity driver.

> **Bench use only. Keep the fiber disconnected from the UF-WIFI.** The image does not register an ONU or carry GPON traffic. The verified bench device starts from bank 0 with a single bootable image. Do not use this initramfs with sysupgrade, web updates or TFTP recovery.

[Documentation](docs/README.md) · [Build and run](openwrt/README.md) · [Status](docs/STATUS.md) · [Roadmap](docs/planning/ROADMAP.md) · [Contributing](CONTRIBUTING.md)

## Try it without a board

On Linux, run the source tests from the repository root with Bash, Python 3.10+, GCC and `hexdump`. These tests use synthetic data and pseudoterminals. They require no downloads, credentials or hardware.

```sh
bash tests/run.sh
```

To build the image, check the [host dependencies and radio database](openwrt/README.md) first. Run these commands from the repository root.

```sh
bash openwrt/build.sh --download
bash tests/run.sh --full
```

The build produces `openwrt/UF-WIFI-RAM.uImage` and its device tree. The repository contains [reference hashes](openwrt/SHA256SUMS). Generated binaries stay local.

## Current status

| Image | Evidence |
| --- | --- |
| Installed `9c457380` | Bank 0 on the bench unit. See [hardware observations](docs/bench/RESULTS.md#hardware-observations). |
| Recorded RAM build `ad9a5e23` | [Reproducible local build](docs/bench/RESULTS.md#current-build) with virtual GPON tests. |
| RAM candidate `ef7f7114` | [Wait for O5, start DHCP and check DNS routes](docs/bench/RESULTS.md#ram-candidate). Tested locally under MIPS emulation. |
| RAM router `75c3986e` | [LAN, AP client and PPPoE tests](docs/bench/RESULTS.md#ram-router). This 4,667,639-byte image exceeds the 4 MiB bank size. Keep it in the emulator. |

On hardware, the board boots from RAM, Ethernet links at 1 Gb/s and a PC detects the 2.4 GHz access point. The GPON lane is still off. Optical activation, OLT registration and traffic over fiber are unverified. See the [detailed status](docs/STATUS.md).

## Find your way

| Goal | Start here |
| --- | --- |
| Open LuCI, run diagnostics or set up Wi-Fi on the board | [Use the running board](docs/USAGE.md) |
| Prepare and run a bench test | [Bench guide](docs/bench/BENCH-GUIDE.md) and [preparation](docs/bench/PREPARATION.md) |
| Recover a unit that does not boot | [Recovery](docs/bench/RECOVERY.md) |
| Test without a board | [MIPS emulation](openwrt/README.md#optional-mips-emulation) and [virtual kernel](openwrt/README.md#optional-virtual-kernel-test) |
| Try the DHCP and Wi-Fi recovery candidate | [RAM candidate](openwrt/README.md#ram-candidate) |
| Share IPv4 from the ONU to LAN and AP clients | [RAM router](openwrt/README.md#ram-router) |
| Check the recorded build `ad9a5e23` | [Test results](docs/bench/RESULTS.md#current-build) |
| Find open work | [Backlog of 29 GPON items](docs/planning/BACKLOG.md) |

## Project layout

| Path | Contents |
| --- | --- |
| [docs/](docs/README.md) | Status, bench guides, results and planning |
| [openwrt/](openwrt/README.md) | Image build, device tree, PC tools and example records |
| [openwrt/gpon/](openwrt/gpon/README.md) | GPON drivers, diagnostics and the virtual ONU |
| [openwrt/luci/](openwrt/luci) | Web interface |
| [openwrt/wifi/](openwrt/wifi) | Access point, WDS and radio checks |
| [scripts/](scripts) | Serial console, bench kit and backlog checks |
| [tests/](tests) | Test runner, tests and recorded test data |

<details>
<summary>Main source files</summary>

| Path | Purpose |
| --- | --- |
| [build.sh](openwrt/build.sh) | Prepare pinned upstream sources and build the recorded image or a separate RAM candidate |
| [ramfs.py](openwrt/ramfs.py) | Assemble the temporary filesystem and network configuration |
| [uf-id](openwrt/uf-id) | Edit inventory fields and local network settings for one boot |
| [uf-ap](openwrt/wifi/uf-ap) | Radio checks, access point and WDS controls |
| [recover.sh](openwrt/wifi/recover.sh) | Recover an existing AP or WDS session in the candidate image |
| [uf-ipoe](openwrt/gpon/uf-ipoe) | Wait for the first GPON grant, manage DHCPv4, routing and DNS on the ONU and reconnect after a newer grant |
| [uf-ppp](openwrt/gpon/uf-ppp) | Connect by PPPoE with a user name and password in the RAM router and isolate the panel from that link |
| [rtl9607c_gpon.c](openwrt/gpon/rtl9607c_gpon.c) | Add read-only GPON and switch diagnostics to the Linux DSA driver |
| [rtl9607c_controller.c](openwrt/gpon/rtl9607c_controller.c) | Bind the switch register map, consume downstream messages, queue O5 replies and track provisioning changes |
| [rtl9607c_onu.c](openwrt/gpon/rtl9607c_onu.c) | Manage the GPON serial and Linux `pon0` MAC and handle Ethernet RX/TX for a provisioned service |
| [rtl9607c_channel.h](openwrt/gpon/rtl9607c_channel.h) | Inspect GTC status, decode downstream messages and validate replies against a controller's grant window |
| [rtl9607c_data.h](openwrt/gpon/rtl9607c_data.h) | Encode and decode switch tags and define the controller interface |
| [onu_activation.c](openwrt/gpon/onu_activation.c) | Process synthetic activation messages, grants, signal loss and timeouts |
| [guarded.py](openwrt/gpon/guarded.py) | Verify the image, boot it in RAM or query an existing session |

</details>

## License

[GPL-2.0-only](LICENSE), except for MediaTek's radio firmware notice. See [licensing](docs/LICENSING.md) for third-party components. This is an independent project, not affiliated with Ubiquiti, Realtek, MediaTek or OpenWrt.
