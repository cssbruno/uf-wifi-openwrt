# OpenWrt for the Ubiquiti UF-WIFI

A GPON router image for the **UFiber WiFi rev. 1.0 (UF-WIFI, Realtek RTL9607C rev. A)**, with its own Linux driver for the fiber side. It is installed in flash bank 1 and starts at power-on. Bank 0 is never written, so you can always go back to it.

It combines Linux 6.18.68, OpenWrt 25.12.6 programs compiled from source, the MediaTek MT7603 Wi-Fi driver and a LuCI panel made for this router.

> **Experimental.** No version has registered with a provider's equipment yet. See [what is proven](#what-is-proven) before you connect a fiber.

[Build and install](openwrt/README.md) · [Use the router](docs/USAGE.md) · [Status](docs/STATUS.md) · [All documents](docs/README.md) · [Contributing](CONTRIBUTING.md)

## What it does

- **Fiber** — GPON registration, OMCI, serial number, GPON password (SLID) and VLAN, with automatic reconnection. The driver blocks all light until the provider authorizes the router.
- **Internet** — DHCP or PPPoE, NAT with a software fast path, forwarded ports, and IPv6 if you turn it on.
- **Wi-Fi** — 2.4 GHz with WPA2 or WPA3, a guest network, hours without Wi-Fi and a channel scan.
- **Home network** — Names and fixed addresses for devices, pauses and daily hours, and a choice of name servers.
- **Protection** — Stateful firewall, limits for floods and port scans, protection against false ARP and DHCP answers, and optional lists, UPnP and approval of new devices.
- **Panel** — English and Brazilian Portuguese, connection history, backup, undo and image updates from the browser.
- **Programs** — Packages from OpenWrt's servers. They and all settings stay in flash after a restart.

## What is proven

| Part | State |
| --- | --- |
| Start from bank 1 and the panel | An earlier version of this image ran on a UF-WIFI. |
| Laser chip | That version refused the order with error 67. The cause is fixed, but the corrected version has not run on the board. |
| Registration, OMCI and traffic over fiber | Tested only against a simulated provider on the PC. |
| Panel, Wi-Fi, firewall, updates and packages | Tested on a virtual board with simulated radio and flash. |
| Speed | Only counted in instructions per frame on a virtual board. Nothing was measured on the real one. |

[Project status](docs/STATUS.md) has the details and [results](docs/bench/RESULTS.md) the measurements.

## Build and install

You need Linux on x86-64, about 20 GB of disk and the [host packages](openwrt/README.md#1-prepare-a-linux-x86-64-host). The build reads the panel login and the Wi-Fi passphrase from [two private files](openwrt/README.md#2-write-the-two-passwords).

```sh
bash openwrt/build.sh --download
bash openwrt/stack/build.sh
bash openwrt/build.sh
```

The image is `work/uf-wifi-build/fiber-bank/UF-WIFI-FIBER-BANK1.uImage`. **It contains your Wi-Fi passphrase, so never publish it.**

Install it once over the serial console, with the fiber disconnected:

```sh
python3 -B openwrt/fiber_bank.py --install
```

After that, update from the panel with **System → Update**. The installer accepts only a unit whose bank 0 holds the exact image recorded for the one board of this project. Other units are refused before anything is written. See [install](openwrt/README.md#4-install-in-bank-1) for the steps, the return to bank 0 and what to do after a power cut.

## First use

1. Join the router's Wi-Fi or connect a LAN cable, and open `https://192.168.58.1`.
2. On **Internet**, enter the VLAN, the GPON password and the PPPoE login that the provider gave you, and save. Leave empty what you did not get.
3. Connect the fiber. The page shows each step up to the internet connection, and what to do if one fails.

## Test without a router

These tests need Bash, Python 3.10 or later, GCC and `hexdump`, but no download, password or hardware.

```sh
bash tests/run.sh
```

With a built image, `bash tests/run.sh --full` runs all tests of the PC. The [build guide](openwrt/README.md#tests) lists the ones on emulated MIPS and on the virtual board.

## Project layout

| Path | Contents |
| --- | --- |
| [openwrt/](openwrt/README.md) | Image build, installer and PC tools |
| [openwrt/gpon/](openwrt/gpon/README.md) | GPON driver and kernel patches |
| [openwrt/fiber/](openwrt/fiber) | Services of the router: laser, devices, firewall, guests, IPv6 and updates |
| [openwrt/panel/](openwrt/panel) | Pages, theme and translation of the panel |
| [openwrt/stack/](openwrt/stack) | Compiler and OpenWrt programs from source |
| [openwrt/wifi/](openwrt/wifi) | Radio files and access point |
| [docs/](docs/README.md) | Use, status, bench guides and planning |
| [tests/](tests) | Tests on the PC, on emulated MIPS and on virtual boards |

## License

[GPL-2.0-only](LICENSE), except for MediaTek's radio firmware notice. See [licensing](docs/LICENSING.md) for third-party components. This is an independent project, not affiliated with Ubiquiti, Realtek, MediaTek or OpenWrt.
