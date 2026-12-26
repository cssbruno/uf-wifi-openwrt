# OpenWrt for the Ubiquiti UF-WIFI

Turns the **UFiber WiFi rev. 1.0 (UF-WIFI, Realtek RTL9607C)** into a full OpenWrt router, with an open Linux driver for the fiber.

> **Experimental.** It has not registered with a provider yet. See the [status](docs/STATUS.md) before you connect a fiber.

- **Fiber** — GPON and OMCI, with your serial number, password and VLAN
- **Internet** — DHCP or PPPoE, NAT, port forwarding and IPv6
- **Wi-Fi** — 2.4 GHz, WPA2 and WPA3, guest network with codes
- **Home** — WireGuard VPN, ad blocking, smart home network, second internet connection, usage per device
- **Security** — Firewall, flood and scan limits, block lists, two-step sign-in
- **Web panel** — English and Brazilian Portuguese, with updates, backup and packages

## Install

You need Linux on x86-64, about 20 GB of disk, and a serial cable for the first installation. First [prepare the PC](docs/BUILD.md#1-prepare-the-pc) and [write the two passwords](docs/BUILD.md#2-write-the-two-passwords).

```sh
bash openwrt/build.sh --download
bash openwrt/stack/build.sh
bash openwrt/build.sh
python3 -B openwrt/fiber_bank.py --install
```

Then open `https://192.168.58.1`. Later versions go in from the panel. The original system in bank 0 is never written.

> The installer refuses every unit except the one board of this project. The image contains your Wi-Fi password, so never publish it.

## Documentation

| | |
| --- | --- |
| [Build](docs/BUILD.md) · [Install](docs/INSTALL.md) · [Use](docs/USAGE.md) | From the source to a working router |
| [Status](docs/STATUS.md) | What works and what is not tested |
| [Recovery](docs/bench/RECOVERY.md) | If the router does not start |
| [All documents](docs/README.md) | Features, driver, tests and planning |
| [Contributing](CONTRIBUTING.md) · [Security](SECURITY.md) | How to help and report problems |

## License

[GPL-2.0-only](LICENSE), with [exceptions for third-party parts](docs/LICENSING.md). Not affiliated with Ubiquiti, Realtek, MediaTek or OpenWrt.
